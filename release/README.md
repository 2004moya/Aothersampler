# Aothersample 编译产物

- `Aothersample.so` — Android arm64-v8a 外置重采样器共享库，适用于 OpenUtauMobile（OUM）的“外置重采样器”导入。
  - 导出入口：`main`、`aothe_main`、`aothe_render`、`resample`、`utau_resample`
  - OpenMP 已静态链接，仅依赖 Android 系统库 `libc.so` / `libm.so` / `libdl.so`
- `Aothersample.exe` — Windows 32 位 UTAU 重采样器（新版 Aothersample，含升调部分共振峰跟踪与高低音音色优化）
