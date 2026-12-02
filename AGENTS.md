# AGENT必须遵循的开发规范

> 说明：以下 C++ 开发规范适用于 `firmware/` 目录下的嵌入式固件代码；其他子目录（如后续引入的插件代码）遵循各自语言与框架的约定。

## 1. 语言基准与编译约束

- 业务与组件代码统一使用 **C++（`.hpp` / `.cpp`）**，头文件使用 `#pragma once`，不新增 C 风格源文件（`.c` / `.h`）。
- **强制使用 C++17 及以上现代语法（C++17 / C++20 / C++23）**，禁止使用 C 风格或 C++17 之前的旧写法。
- 遵守 `-fno-exceptions -fno-rtti` 约束：
  - 禁止使用 `throw`、`try / catch`、`dynamic_cast`、`typeid`。
  - 访问 `std::optional` 时先判空再用 `*opt` / `opt->...`，禁止调用 `.value()`。
  - 访问 `std::variant` 时使用 `std::visit` 或 `std::get_if`，禁止直接调用 `std::get`。

## 2. 命名规范

- **命名空间**：大驼峰（PascalCase），常见全称缩写保持全大写（如 `LLM`、`LLM::Detail`、`HTTP`、`WiFi`）。
  - 对外公开 API 放在 `<Module>` 下；模块内部跨 `.cpp` 共享的实现放在 `<Module>::Detail` 下。
  - 仅当前 `.cpp` 文件私有的辅助函数、常量和局部类型放在匿名命名空间 `namespace { ... }` 中，禁止使用文件级 `static`。
- **类型（`class` / `struct` / `enum class` / `using` 别名）**：大驼峰（如 `Client`、`StreamEvent`、`JsonPtr`）。
- **函数与变量**：蛇形命名（`snake_case`）；类的私有成员变量加末尾下划线（如 `config_`、`line_buf_`）。
- **编译期常量**：全大写蛇形命名（`UPPER_SNAKE_CASE`，如 `DEFAULT_TIMEOUT_MS`、`TAG`、`SYSTEM_PROMPT`）。

## 3. 现代 C++17+ 语法要求

| 场景 | 必须使用（C++17+） | 禁止使用（旧写法） |
| :--- | :--- | :--- |
| 嵌套命名空间 | `namespace LLM::Detail { ... }` | 多层嵌套 `namespace LLM { namespace Detail { ... } }` |
| 常量定义 | `constexpr` / `inline constexpr std::string_view` | `#define` 常量宏 |
| 无参函数 | `void foo()` | `void foo(void)` |
| 未使用参数 | `[[maybe_unused]] void *arg` | `(void)arg;` |
| 类型别名 | `using JsonPtr = ...;` | `typedef ... JsonPtr;` |
| 枚举类型 | `enum class StreamEventType` | 无作用域 `enum` |
| 条件初始化 | `if (const auto err = fn(); err != 0)` | 先在外部声明变量再 `if` |
| 容器遍历 | 范围 `for` + 结构化绑定 `for (const auto &[k, v] : map)` | 手写迭代器或下标循环 |
| 只读字符串传参/切片 | `std::string_view`（`.starts_with()` / `.ends_with()`） | `const char*` + `strncmp` / `strncasecmp` |
| 连续序列只读传参 | `std::span<const T>` | 指针 + 长度 `(const T*, size_t)` |
| 固定长度数组 | `std::array`（配合 CTAD） | C 数组 + `sizeof(a) / sizeof(a[0])` |
| 可选值 | `std::optional<T>` | `bool has_xxx` + 独立字段 |
| 多类型值 | `std::variant<...>` + `std::visit` | 手写枚举 + `union` |
| 结构体构造 | C++20 指定初始化器 `.field = val` / `{}` 初始化 | `memset(&s, 0, sizeof(s))` |
| 返回值检查 | 错误码、句柄、查询结果标注 `[[nodiscard]]` | 忽略关键返回值 |
| 算法与拷贝 | `std::copy_n`、`std::ranges::equal` 等 `<algorithm>` / `<ranges>` | `strncpy`、`memcpy` 裸操作字符串 |

## 4. 资源管理与常用约定

- **严格 RAII**：所有动态内存与 C 库句柄必须使用 `std::unique_ptr<T, Deleter>` 或 RAII 类管理，禁止裸 `new` / `delete` / `malloc` / `free` 及 `goto cleanup`。
- **零开销删除器**：自定义删除器优先写成空结构体函数对象（重载 `operator()` 并标注 `noexcept`）。
- **`std::string_view` 使用规则**：仅作只读视图，不持有内存；跨作用域保存时显式转为 `std::string`；不保证以 `'\0'` 结尾，输出时必须显式传长度（如 `%.*s` 或 `std::fwrite`）。
- **避免重型标准库头文件**：不引入 `<iostream>`、`<regex>` 等重型头文件，输出使用 `<cstdio>`。

---

# Git 提交规范

## 1. 提交消息格式

```text
<类型>(<作用域>): <描述>
```

- **类型**：使用中文（见下表）。
- **作用域**：使用英文（如 `llm`、`main`、`wifi`、`audio`、`config`、`build` 等）。
- **描述**：除专有术语外，全部使用中文。
- 标题保持一行；需要补充动机、影响或验证时，在空行后写正文，正文同样使用中文。

## 2. 类型对照表

| 英文 | 中文 | 说明 |
| :--- | :--- | :--- |
| `feat` | 新增 | 新功能 |
| `fix` | 修复 | Bug 修复 |
| `refactor` | 重构 | 代码重构 |
| `chore` | 杂项 | 构建、工具等 |
| `docs` | 文档 | 文档更新 |
| `style` | 样式 | 代码格式 |
| `test` | 测试 | 测试相关 |
| `perf` | 性能 | 性能优化 |
| `ci` | 持续集成 | CI/CD |
| `build` | 构建 | 构建系统 |

## 3. 分组原则

1. **按业务功能分组**：同一功能的更改放在一个提交。
2. **测试单独提交**：测试代码与功能代码分开提交。
3. **精确分组**：同一文件包含多个业务变更时按 hunk 拆分，禁止把无关改动混入同一提交。

## 4. 示例

```text
新增(llm): 实现 OpenAI 兼容流式调用接口

- 支持自定义 base_url、api_key 与 HTTPS 证书校验
- 支持标准与任意自定义 JSON 参数合并
- 支持 SSE 增量解析与回调提前中断
```
