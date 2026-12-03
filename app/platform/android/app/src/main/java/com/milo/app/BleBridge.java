package com.milo.app;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothStatusCodes;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;
import android.util.Log;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Android 真机 BLE GATT 桥接器：负责权限申请、扫描、连接、MTU 512 协商、Notify 订阅与可靠分片写入。
 */
public final class BleBridge {
    private static final String TAG = "MiloBleBridge";
    public static final int REQ_BLE_PERMISSIONS = 10086;

    private static final UUID SERVICE_UUID =
            UUID.fromString("4d494c4f-0001-4000-8000-00805f9b34fb");
    private static final UUID CHAR_CMD_WRITE_UUID =
            UUID.fromString("4d494c4f-0002-4000-8000-00805f9b34fb");
    private static final UUID CHAR_RESP_NOTIFY_UUID =
            UUID.fromString("4d494c4f-0003-4000-8000-00805f9b34fb");
    private static final UUID CHAR_DEV_INFO_UUID =
            UUID.fromString("4d494c4f-0004-4000-8000-00805f9b34fb");
    private static final UUID CCCD_UUID =
            UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final String NAME_PREFIX = "Milo-";

    private static final class DiscoveredEntry {
        final BluetoothDevice device;
        String name;
        int rssi;

        DiscoveredEntry(BluetoothDevice device, String name, int rssi) {
            this.device = device;
            this.name = name;
            this.rssi = rssi;
        }
    }

    private static volatile BleBridge sInstance;

    private final Activity activity;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final BluetoothManager bluetoothManager;
    private final Map<String, DiscoveredEntry> discovered = new LinkedHashMap<>();

    private volatile boolean pendingScanAfterPerm = false;
    private volatile boolean scanning = false;
    private volatile int currentMtu = 23;

    private BluetoothGatt gatt;
    private BluetoothGattCharacteristic cmdWriteChar;
    private BluetoothGattCharacteristic respNotifyChar;
    private BluetoothGattCharacteristic devInfoChar;

    private volatile CountDownLatch connectLatch;
    private volatile boolean connectSucceeded = false;

    private volatile CountDownLatch readLatch;
    private volatile String lastReadResult = "{}";

    private volatile CountDownLatch writeLatch;
    private volatile boolean lastWriteOk = false;

    private final Runnable stopScanRunnable = this::stopScan;

    private BleBridge(Activity activity) {
        this.activity = activity;
        this.bluetoothManager =
                (BluetoothManager) activity.getSystemService(Context.BLUETOOTH_SERVICE);
    }

    public static synchronized void init(Activity activity) {
        sInstance = new BleBridge(activity);
        String filesDir = activity.getFilesDir() != null ? activity.getFilesDir().getAbsolutePath() : "";
        nativeAttachBridge(sInstance, filesDir);
    }

    public static synchronized void onDestroy(Activity activity) {
        if (sInstance != null && sInstance.activity == activity) {
            sInstance.stopScan();
            sInstance.disconnect();
        }
    }

    public static void onRequestPermissionsResult(int requestCode, int[] grantResults) {
        BleBridge inst = sInstance;
        if (inst == null || requestCode != REQ_BLE_PERMISSIONS) {
            return;
        }
        boolean allGranted = grantResults != null && grantResults.length > 0;
        if (allGranted) {
            for (int r : grantResults) {
                if (r != PackageManager.PERMISSION_GRANTED) {
                    allGranted = false;
                    break;
                }
            }
        }
        if (allGranted && inst.pendingScanAfterPerm) {
            inst.pendingScanAfterPerm = false;
            inst.startScanInternal();
        } else {
            inst.pendingScanAfterPerm = false;
            inst.mainHandler.post(() -> nativeOnScanResult(new String[0], new String[0], new int[0]));
        }
    }

    private static native void nativeAttachBridge(BleBridge bridge, String filesDir);
    private static native void nativeOnScanResult(String[] ids, String[] names, int[] rssis);
    private static native void nativeOnNotifyChunk(byte[] chunk);
    private static native void nativeOnConnectionChanged(boolean connected, int mtu);

    private boolean hasBlePermissions() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            return activity.checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN)
                    == PackageManager.PERMISSION_GRANTED
                    && activity.checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                    == PackageManager.PERMISSION_GRANTED;
        }
        return activity.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                == PackageManager.PERMISSION_GRANTED;
    }

    private void requestBlePermissions() {
        mainHandler.post(() -> {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                activity.requestPermissions(
                        new String[]{
                                Manifest.permission.BLUETOOTH_SCAN,
                                Manifest.permission.BLUETOOTH_CONNECT,
                        },
                        REQ_BLE_PERMISSIONS);
            } else {
                activity.requestPermissions(
                        new String[]{Manifest.permission.ACCESS_FINE_LOCATION},
                        REQ_BLE_PERMISSIONS);
            }
        });
    }

    private final ScanCallback scanCallback = new ScanCallback() {
        @SuppressLint("MissingPermission")
        @Override
        public void onScanResult(int callbackType, ScanResult result) {
            if (result == null || result.getDevice() == null) {
                return;
            }
            BluetoothDevice dev = result.getDevice();
            String advName = null;
            boolean hasMiloService = false;
            if (result.getScanRecord() != null) {
                advName = result.getScanRecord().getDeviceName();
                List<ParcelUuid> uuids = result.getScanRecord().getServiceUuids();
                if (uuids != null) {
                    for (ParcelUuid u : uuids) {
                        if (SERVICE_UUID.equals(u.getUuid())) {
                            hasMiloService = true;
                            break;
                        }
                    }
                }
            }
            if (advName == null || advName.isEmpty()) {
                advName = dev.getName();
            }
            boolean hasPrefix = advName != null && advName.startsWith(NAME_PREFIX);
            if (!hasMiloService && !hasPrefix) {
                return;
            }

            String displayName = (advName != null && !advName.isEmpty()) ? advName : "Milo";
            String addr = dev.getAddress();
            synchronized (discovered) {
                DiscoveredEntry entry = discovered.get(addr);
                if (entry == null) {
                    discovered.put(addr, new DiscoveredEntry(dev, displayName, result.getRssi()));
                } else {
                    entry.name = displayName;
                    entry.rssi = result.getRssi();
                }
                emitScanSnapshotLocked();
            }
        }

        @Override
        public void onScanFailed(int errorCode) {
            Log.e(TAG, "BLE scan failed: code=" + errorCode);
            scanning = false;
        }
    };

    private void emitScanSnapshotLocked() {
        List<DiscoveredEntry> sorted = new ArrayList<>(discovered.values());
        Collections.sort(sorted, Comparator.comparingInt((DiscoveredEntry e) -> e.rssi).reversed());
        final String[] ids = new String[sorted.size()];
        final String[] names = new String[sorted.size()];
        final int[] rssis = new int[sorted.size()];
        for (int i = 0; i < sorted.size(); i++) {
            ids[i] = sorted.get(i).device.getAddress();
            names[i] = sorted.get(i).name;
            rssis[i] = sorted.get(i).rssi;
        }
        mainHandler.post(() -> nativeOnScanResult(ids, names, rssis));
    }

    public boolean startScan() {
        if (!hasBlePermissions()) {
            pendingScanAfterPerm = true;
            requestBlePermissions();
            return true;
        }
        return startScanInternal();
    }

    @SuppressLint("MissingPermission")
    private boolean startScanInternal() {
        BluetoothAdapter adapter = bluetoothManager != null ? bluetoothManager.getAdapter() : null;
        if (adapter == null || !adapter.isEnabled()) {
            Log.w(TAG, "Bluetooth adapter unavailable or disabled");
            return false;
        }
        BluetoothLeScanner scanner = adapter.getBluetoothLeScanner();
        if (scanner == null) {
            return false;
        }

        stopScan();
        synchronized (discovered) {
            discovered.clear();
        }
        ScanSettings settings = new ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
                .build();
        scanner.startScan(null, settings, scanCallback);
        scanning = true;
        mainHandler.removeCallbacks(stopScanRunnable);
        mainHandler.postDelayed(stopScanRunnable, 10000);
        Log.i(TAG, "BLE scan started");
        return true;
    }

    @SuppressLint("MissingPermission")
    public void stopScan() {
        mainHandler.removeCallbacks(stopScanRunnable);
        if (!scanning) {
            return;
        }
        scanning = false;
        BluetoothAdapter adapter = bluetoothManager != null ? bluetoothManager.getAdapter() : null;
        if (adapter != null && adapter.isEnabled() && hasBlePermissions()) {
            BluetoothLeScanner scanner = adapter.getBluetoothLeScanner();
            if (scanner != null) {
                try {
                    scanner.stopScan(scanCallback);
                } catch (Exception e) {
                    Log.w(TAG, "stopScan error: " + e.getMessage());
                }
            }
        }
    }

    private final BluetoothGattCallback gattCallback = new BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        @Override
        public void onConnectionStateChange(BluetoothGatt g, int status, int newState) {
            if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
                Log.i(TAG, "GATT connected, requesting MTU 512");
                if (!g.requestMtu(512)) {
                    g.discoverServices();
                }
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                Log.i(TAG, "GATT disconnected (status=" + status + ")");
                cleanupGattHandles();
                if (connectLatch != null) {
                    connectSucceeded = false;
                    connectLatch.countDown();
                }
                mainHandler.post(() -> nativeOnConnectionChanged(false, 23));
            }
        }

        @SuppressLint("MissingPermission")
        @Override
        public void onMtuChanged(BluetoothGatt g, int mtu, int status) {
            currentMtu = (status == BluetoothGatt.GATT_SUCCESS && mtu >= 23) ? mtu : 23;
            Log.i(TAG, "MTU negotiated: " + currentMtu);
            g.discoverServices();
        }

        @SuppressLint("MissingPermission")
        @Override
        public void onServicesDiscovered(BluetoothGatt g, int status) {
            if (status != BluetoothGatt.GATT_SUCCESS) {
                failConnect();
                return;
            }
            BluetoothGattService svc = g.getService(SERVICE_UUID);
            if (svc == null) {
                Log.e(TAG, "Milo GATT service not found");
                failConnect();
                return;
            }
            cmdWriteChar = svc.getCharacteristic(CHAR_CMD_WRITE_UUID);
            respNotifyChar = svc.getCharacteristic(CHAR_RESP_NOTIFY_UUID);
            devInfoChar = svc.getCharacteristic(CHAR_DEV_INFO_UUID);
            if (cmdWriteChar == null || respNotifyChar == null) {
                Log.e(TAG, "Required Milo GATT characteristics missing");
                failConnect();
                return;
            }

            g.setCharacteristicNotification(respNotifyChar, true);
            BluetoothGattDescriptor cccd = respNotifyChar.getDescriptor(CCCD_UUID);
            if (cccd != null) {
                boolean ok;
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    ok = g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                            == BluetoothStatusCodes.SUCCESS;
                } else {
                    cccd.setValue(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE);
                    ok = g.writeDescriptor(cccd);
                }
                if (!ok) {
                    Log.w(TAG, "CCCD write failed, continuing anyway");
                    completeConnect();
                }
            } else {
                completeConnect();
            }
        }

        @Override
        public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor descriptor, int status) {
            if (CCCD_UUID.equals(descriptor.getUuid())) {
                completeConnect();
            }
        }

        @Override
        public void onCharacteristicRead(BluetoothGatt g, BluetoothGattCharacteristic chr, byte[] value, int status) {
            handleCharRead(value, status);
        }

        @SuppressWarnings("deprecation")
        @Override
        public void onCharacteristicRead(BluetoothGatt g, BluetoothGattCharacteristic chr, int status) {
            handleCharRead(chr.getValue(), status);
        }

        @Override
        public void onCharacteristicWrite(BluetoothGatt g, BluetoothGattCharacteristic chr, int status) {
            lastWriteOk = (status == BluetoothGatt.GATT_SUCCESS);
            if (writeLatch != null) {
                writeLatch.countDown();
            }
        }

        @Override
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic chr, byte[] value) {
            if (CHAR_RESP_NOTIFY_UUID.equals(chr.getUuid()) && value != null) {
                nativeOnNotifyChunk(value);
            }
        }

        @SuppressWarnings("deprecation")
        @Override
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic chr) {
            if (CHAR_RESP_NOTIFY_UUID.equals(chr.getUuid()) && chr.getValue() != null) {
                nativeOnNotifyChunk(chr.getValue());
            }
        }
    };

    private void handleCharRead(byte[] value, int status) {
        if (status == BluetoothGatt.GATT_SUCCESS && value != null && value.length > 0) {
            lastReadResult = new String(value, StandardCharsets.UTF_8);
        } else {
            lastReadResult = "{}";
        }
        if (readLatch != null) {
            readLatch.countDown();
        }
    }

    private void completeConnect() {
        connectSucceeded = true;
        if (connectLatch != null) {
            connectLatch.countDown();
        }
        final int mtu = currentMtu;
        mainHandler.post(() -> nativeOnConnectionChanged(true, mtu));
    }

    private void failConnect() {
        connectSucceeded = false;
        if (connectLatch != null) {
            connectLatch.countDown();
        }
    }

    private void cleanupGattHandles() {
        cmdWriteChar = null;
        respNotifyChar = null;
        devInfoChar = null;
    }

    @SuppressLint("MissingPermission")
    public boolean connect(String address) {
        if (!hasBlePermissions()) {
            requestBlePermissions();
            return false;
        }
        stopScan();
        disconnect();

        BluetoothDevice target = null;
        synchronized (discovered) {
            DiscoveredEntry entry = discovered.get(address);
            if (entry != null) {
                target = entry.device;
            }
        }
        if (target == null) {
            BluetoothAdapter adapter = bluetoothManager != null ? bluetoothManager.getAdapter() : null;
            if (adapter != null) {
                try {
                    target = adapter.getRemoteDevice(address);
                } catch (IllegalArgumentException ignored) {
                }
            }
        }
        if (target == null) {
            return false;
        }

        connectSucceeded = false;
        connectLatch = new CountDownLatch(1);
        currentMtu = 23;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            gatt = target.connectGatt(activity, false, gattCallback, BluetoothDevice.TRANSPORT_LE);
        } else {
            gatt = target.connectGatt(activity, false, gattCallback);
        }
        if (gatt == null) {
            return false;
        }
        try {
            boolean done = connectLatch.await(6, TimeUnit.SECONDS);
            if (!done || !connectSucceeded) {
                disconnect();
                return false;
            }
            return true;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            disconnect();
            return false;
        }
    }

    @SuppressLint("MissingPermission")
    public void disconnect() {
        BluetoothGatt g = gatt;
        gatt = null;
        cleanupGattHandles();
        if (g != null) {
            try {
                g.disconnect();
                g.close();
            } catch (Exception ignored) {
            }
        }
    }

    public int getCurrentMtu() {
        return currentMtu;
    }

    @SuppressLint("MissingPermission")
    public String readDevInfoJson() {
        BluetoothGatt g = gatt;
        BluetoothGattCharacteristic chr = devInfoChar;
        if (g == null || chr == null) {
            return "{}";
        }
        lastReadResult = "{}";
        readLatch = new CountDownLatch(1);
        if (!g.readCharacteristic(chr)) {
            return "{}";
        }
        try {
            readLatch.await(4, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return lastReadResult;
    }

    @SuppressLint("MissingPermission")
    public boolean writeChunk(byte[] chunk) {
        BluetoothGatt g = gatt;
        BluetoothGattCharacteristic chr = cmdWriteChar;
        if (g == null || chr == null || chunk == null) {
            return false;
        }
        lastWriteOk = false;
        writeLatch = new CountDownLatch(1);
        boolean started;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            started = g.writeCharacteristic(chr, chunk, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
                    == BluetoothStatusCodes.SUCCESS;
        } else {
            chr.setWriteType(BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT);
            chr.setValue(chunk);
            started = g.writeCharacteristic(chr);
        }
        if (!started) {
            return false;
        }
        try {
            return writeLatch.await(4, TimeUnit.SECONDS) && lastWriteOk;
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return false;
        }
    }
}
