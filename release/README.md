# Aothersampler 编译产物

- `Aothersampler.so` — Android arm64-v8a 外置重采样器共享库，适用于 OpenUtauMobile（OUM）的“外置重采样器”导入。
  - 导出入口：`aothe_main`、`aothe_render`、`resample`、`utau_resample`
  - 静态链接 OpenMP，仅依赖 Android 系统库 `libc.so` / `libm.so` / `libdl.so`
  - 16 KB 页对齐，SONAME 为 `Aothersampler.so`
- `Aothersampler.exe` — Windows 32 位 UTAU 重采样器（2027-01-01 最新版源码对应构建）
