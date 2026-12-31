# TGU_Vision_2027_demo 协作指南

本指南适用于整个仓库。项目源自同济 SuperPower 的 `sp_vision_25`。了解上游环境、数据流和目录设计可读 [bak/readme.md 第 3 节](bak/readme.md)。确认当前版本的可执行文件、参数和依赖时，以 [顶层 CMakeLists.txt](CMakeLists.txt)、对应入口的 `main()` 和实际加载的 YAML 为准。

## 职责

| 内容 | 入口 |
| -- | --- |
| 应用如何组织各模块 | `src/` 下每个可执行目标有自己的入口 |
| 视觉算法 | `tasks/` 按功能分目录；复用模块时先查看对应的 CMake 目标和现有调用方 |
| 相机、通信与导航接口 | `io/` 封装设备访问，`io/ros2/` 实现可选的导航通信 |
| 日志、图像工具、录像与回放数据 | `tools/` 提供公共实现，`assets/demo/` 提供示例录像及配套文本 |
| 模型与运行参数 | `assets/` 存放模型，`configs/` 存放 YAML；先确定入口实际选择的配置 |
| 验证与标定 | `tests/` 包含独立可执行程序，`calibration/` 包含采集、标定及视频处理工具 |

## 本地构建

使用 C++17 和 CMake 3.16.3 或更高版本。顶层工程设置为 Release。上游文档使用 Ubuntu 22.04，本仓库也包含 Linux x86_64 和 aarch64 的工业相机库。排查链接问题时，先核对机器架构与 [io/CMakeLists.txt](io/CMakeLists.txt) 选用的库目录。

- 配置工程需要 OpenCV、OpenVINO、Eigen3、fmt、spdlog、yaml-cpp、nlohmann_json 和 Ceres。I/O 目标还链接 libusb 和仓库中的相机 SDK 库。
- 本地视觉测试无需 ROS 2。缺少 ROS 2 或自定义消息包 `sp_msgs` 时，CMake 会跳过哨兵和话题测试目标。看到跳过提示后若配置仍失败，继续查找日志中首个 `CMake Error`。

## 实机构建

实机为 Ubuntu 24.04。

## 用示例录像验证视觉改动

从仓库根目录执行以下命令，让程序能解析 YAML 中的相对模型路径。使用已被 Git 忽略的 `build/` 存放构建产物。

```sh
cmake -S . -B build
cmake --build build --target detector_video_test -j2
./build/detector_video_test --config-path=configs/demo.yaml --end-index=119 assets/demo/demo.avi
```

## 修改与交接

- 对于任何问题，应当先说明原因和解决方案，等待许可后，再更改。
- 不要改动源自 `sp_vision_25` 的逻辑或代码，如有必要，应当请示。
- C++ 格式遵循 [.clang-format](.clang-format)。修改配置字段时，一并检查读取该字段的代码和使用同一模块的 YAML。
- 按改动选择测试入口。部分 `tests/` 程序会打开真实设备，先查看其 `main()` 再运行。不要在 `tests/` 新增更多的测试文件，如有必要，在 `temp/` 新增。
