#include "core/ble/backends/android_ble_backend.hpp"

#include <mutex>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#include <jni.h>
#endif

namespace Milo::Core::Ble {

namespace {

#ifdef __ANDROID__
constexpr const char *LOG_TAG = "MiloBleJni";

struct JniBridgeState {
    std::mutex mtx;
    JavaVM *vm = nullptr;
    jobject bridge_obj = nullptr;
    jmethodID m_start_scan = nullptr;
    jmethodID m_stop_scan = nullptr;
    jmethodID m_connect = nullptr;
    jmethodID m_disconnect = nullptr;
    jmethodID m_get_mtu = nullptr;
    jmethodID m_read_dev_info = nullptr;
    jmethodID m_write_chunk = nullptr;
    AndroidBleBackend *active_backend = nullptr;
    std::string files_dir;
};

JniBridgeState s_jni;

class JniEnvGuard {
public:
    explicit JniEnvGuard(JavaVM *vm) noexcept : vm_(vm)
    {
        if (!vm_) {
            return;
        }
        const jint res = vm_->GetEnv(reinterpret_cast<void **>(&env_), JNI_VERSION_1_6);
        if (res == JNI_EDETACHED) {
            if (vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK) {
                attached_ = true;
            } else {
                env_ = nullptr;
            }
        } else if (res != JNI_OK) {
            env_ = nullptr;
        }
    }

    ~JniEnvGuard()
    {
        if (attached_ && vm_) {
            vm_->DetachCurrentThread();
        }
    }

    JniEnvGuard(const JniEnvGuard &) = delete;
    JniEnvGuard &operator=(const JniEnvGuard &) = delete;

    [[nodiscard]] JNIEnv *get() const noexcept { return env_; }

private:
    JavaVM *vm_ = nullptr;
    JNIEnv *env_ = nullptr;
    bool attached_ = false;
};

[[nodiscard]] std::string jstring_to_utf8(JNIEnv *env, jstring str)
{
    if (!env || !str) {
        return {};
    }
    const char *chars = env->GetStringUTFChars(str, nullptr);
    if (!chars) {
        return {};
    }
    std::string out{chars};
    env->ReleaseStringUTFChars(str, chars);
    return out;
}
#endif

} // namespace

bool AndroidBleBackend::start_scan()
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        s_jni.active_backend = this;
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_start_scan;
    }
    if (!vm || !obj || !mid) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "start_scan: JNI bridge not initialized");
        return false;
    }
    JniEnvGuard env(vm);
    if (!env.get()) {
        return false;
    }
    return env.get()->CallBooleanMethod(obj, mid) == JNI_TRUE;
#else
    return false;
#endif
}

void AndroidBleBackend::stop_scan()
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_stop_scan;
    }
    if (!vm || !obj || !mid) {
        return;
    }
    JniEnvGuard env(vm);
    if (env.get()) {
        env.get()->CallVoidMethod(obj, mid);
    }
#endif
}

bool AndroidBleBackend::connect(std::string_view device_id)
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    jmethodID m_mtu = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        s_jni.active_backend = this;
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_connect;
        m_mtu = s_jni.m_get_mtu;
    }
    if (!vm || !obj || !mid) {
        return false;
    }
    JniEnvGuard env(vm);
    if (!env.get()) {
        return false;
    }
    const std::string addr{device_id};
    jstring jaddr = env.get()->NewStringUTF(addr.c_str());
    const jboolean ok = env.get()->CallBooleanMethod(obj, mid, jaddr);
    env.get()->DeleteLocalRef(jaddr);
    if (ok == JNI_TRUE && m_mtu) {
        const jint mtu = env.get()->CallIntMethod(obj, m_mtu);
        if (mtu >= MIN_ATT_MTU) {
            mtu_.store(static_cast<uint16_t>(mtu));
        }
    }
    return ok == JNI_TRUE;
#else
    (void)device_id;
    return false;
#endif
}

void AndroidBleBackend::disconnect()
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_disconnect;
    }
    if (vm && obj && mid) {
        JniEnvGuard env(vm);
        if (env.get()) {
            env.get()->CallVoidMethod(obj, mid);
        }
    }
#endif
    if (on_status_) {
        on_status_(ConnectionStatus::Disconnected);
    }
}

std::string AndroidBleBackend::read_dev_info_json()
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_read_dev_info;
    }
    if (!vm || !obj || !mid) {
        return "{}";
    }
    JniEnvGuard env(vm);
    if (!env.get()) {
        return "{}";
    }
    auto jstr = static_cast<jstring>(env.get()->CallObjectMethod(obj, mid));
    std::string out = jstring_to_utf8(env.get(), jstr);
    if (jstr) {
        env.get()->DeleteLocalRef(jstr);
    }
    return out.empty() ? "{}" : out;
#else
    return "{}";
#endif
}

bool AndroidBleBackend::write_chunk(std::span<const uint8_t> chunk)
{
#ifdef __ANDROID__
    JavaVM *vm = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        vm = s_jni.vm;
        obj = s_jni.bridge_obj;
        mid = s_jni.m_write_chunk;
    }
    if (!vm || !obj || !mid) {
        return false;
    }
    JniEnvGuard env(vm);
    if (!env.get()) {
        return false;
    }
    jbyteArray arr = env.get()->NewByteArray(static_cast<jsize>(chunk.size()));
    if (!arr) {
        return false;
    }
    env.get()->SetByteArrayRegion(
        arr, 0, static_cast<jsize>(chunk.size()), reinterpret_cast<const jbyte *>(chunk.data()));
    const jboolean ok = env.get()->CallBooleanMethod(obj, mid, arr);
    env.get()->DeleteLocalRef(arr);
    return ok == JNI_TRUE;
#else
    (void)chunk;
    return false;
#endif
}

void AndroidBleBackend::on_jni_scan_result(const std::vector<ScanDevice> &devices)
{
    if (on_scan_) {
        on_scan_(devices);
    }
}

void AndroidBleBackend::on_jni_notify_chunk(std::span<const uint8_t> bytes)
{
    if (on_notify_) {
        on_notify_(bytes);
    }
}

void AndroidBleBackend::on_jni_connection_changed(bool connected, uint16_t mtu)
{
    mtu_.store(mtu);
    if (on_status_) {
        on_status_(connected ? ConnectionStatus::Connected : ConnectionStatus::Disconnected);
    }
}

std::string AndroidBleBackend::app_files_dir()
{
#ifdef __ANDROID__
    std::lock_guard<std::mutex> lock(s_jni.mtx);
    return s_jni.files_dir;
#else
    return {};
#endif
}

} // namespace Milo::Core::Ble

#ifdef __ANDROID__
extern "C" {

JNIEXPORT void JNICALL
Java_com_milo_app_BleBridge_nativeAttachBridge(JNIEnv *env,
                                               jclass /*clazz*/,
                                               jobject bridge,
                                               jstring files_dir)
{
    using namespace Milo::Core::Ble;
    std::lock_guard<std::mutex> lock(s_jni.mtx);
    env->GetJavaVM(&s_jni.vm);
    if (s_jni.bridge_obj) {
        env->DeleteGlobalRef(s_jni.bridge_obj);
        s_jni.bridge_obj = nullptr;
    }
    s_jni.bridge_obj = env->NewGlobalRef(bridge);
    s_jni.files_dir = jstring_to_utf8(env, files_dir);
    jclass cls = env->GetObjectClass(bridge);
    s_jni.m_start_scan = env->GetMethodID(cls, "startScan", "()Z");
    s_jni.m_stop_scan = env->GetMethodID(cls, "stopScan", "()V");
    s_jni.m_connect = env->GetMethodID(cls, "connect", "(Ljava/lang/String;)Z");
    s_jni.m_disconnect = env->GetMethodID(cls, "disconnect", "()V");
    s_jni.m_get_mtu = env->GetMethodID(cls, "getCurrentMtu", "()I");
    s_jni.m_read_dev_info = env->GetMethodID(cls, "readDevInfoJson", "()Ljava/lang/String;");
    s_jni.m_write_chunk = env->GetMethodID(cls, "writeChunk", "([B)Z");
    env->DeleteLocalRef(cls);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "BleBridge JNI attached successfully");
}

JNIEXPORT void JNICALL
Java_com_milo_app_BleBridge_nativeOnScanResult(JNIEnv *env,
                                               jclass /*clazz*/,
                                               jobjectArray ids,
                                               jobjectArray names,
                                               jintArray rssis)
{
    using namespace Milo::Core::Ble;
    AndroidBleBackend *backend = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        backend = s_jni.active_backend;
    }
    if (!backend || !ids || !names || !rssis) {
        return;
    }

    const jsize count = env->GetArrayLength(ids);
    jint *rssi_vals = env->GetIntArrayElements(rssis, nullptr);
    std::vector<ScanDevice> list;
    list.reserve(static_cast<size_t>(count));
    for (jsize i = 0; i < count; ++i) {
        auto jid = static_cast<jstring>(env->GetObjectArrayElement(ids, i));
        auto jname = static_cast<jstring>(env->GetObjectArrayElement(names, i));
        ScanDevice dev{
            .id = jstring_to_utf8(env, jid),
            .name = jstring_to_utf8(env, jname),
            .rssi = rssi_vals ? static_cast<int>(rssi_vals[i]) : -100,
        };
        if (jid) env->DeleteLocalRef(jid);
        if (jname) env->DeleteLocalRef(jname);
        list.push_back(std::move(dev));
    }
    if (rssi_vals) {
        env->ReleaseIntArrayElements(rssis, rssi_vals, JNI_ABORT);
    }
    backend->on_jni_scan_result(list);
}

JNIEXPORT void JNICALL
Java_com_milo_app_BleBridge_nativeOnNotifyChunk(JNIEnv *env, jclass /*clazz*/, jbyteArray chunk)
{
    using namespace Milo::Core::Ble;
    AndroidBleBackend *backend = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        backend = s_jni.active_backend;
    }
    if (!backend || !chunk) {
        return;
    }
    const jsize len = env->GetArrayLength(chunk);
    jbyte *bytes = env->GetByteArrayElements(chunk, nullptr);
    if (bytes && len > 0) {
        backend->on_jni_notify_chunk(
            std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(bytes),
                                     static_cast<size_t>(len)});
    }
    if (bytes) {
        env->ReleaseByteArrayElements(chunk, bytes, JNI_ABORT);
    }
}

JNIEXPORT void JNICALL
Java_com_milo_app_BleBridge_nativeOnConnectionChanged(JNIEnv * /*env*/,
                                                      jclass /*clazz*/,
                                                      jboolean connected,
                                                      jint mtu)
{
    using namespace Milo::Core::Ble;
    AndroidBleBackend *backend = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_jni.mtx);
        backend = s_jni.active_backend;
    }
    if (backend) {
        backend->on_jni_connection_changed(connected == JNI_TRUE, static_cast<uint16_t>(mtu));
    }
}

} // extern "C"
#endif
