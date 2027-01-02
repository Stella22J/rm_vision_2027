# WLR 无屏网页监控

`wlr` 把带装甲板检测框的最新图像和运行状态写入 `/dev/shm/wlr_dashboard`，网页服务读取这些数据。预览与控制分离，网页只能查看，不能向云台发送指令。

## 无屏编译实例和测试项

从仓库根目录调用 `./run/build.sh`，传入顶层 `CMakeLists.txt` 中的目标名；也可从其他目录用脚本的绝对路径调用。脚本会配置工程并只编译指定目标，不会启动相机、串口或图形窗口。默认使用仓库的 `build/` 目录和 2 个并行任务：

```sh
./run/build.sh wlr
./run/build.sh wlr_web_test detector_video_test
./run/build.sh --list
./run/build.sh -j 4 -B build-arm64 wlr
```

实机通过 SSH 执行时，先进入项目目录；如果项目运行在容器中，也在该容器内执行脚本。编译所需的 OpenCV、OpenVINO 等依赖仍需在运行脚本的环境中安装。

## 实机准备

在仓库根目录编译并确认相机能够运行：

```sh
./run/build.sh wlr
~/.local/opt/MVS/mvs-run ./build/wlr configs/wlr.yaml
```

当前实机的海康 MVS 运行库安装在 `~/.local/opt/MVS`，`mvs-run` 会为程序加载配套的相机控制库和 USB 传输库。相机权限已由实机的 udev 规则授予 `plugdev` 组，运行时不需要 `sudo`。其他机器若已系统级安装 MVS，可按其环境直接运行可执行文件。

`configs/wlr.yaml` 中的 `wlr_show: false` 适合无屏环境。`wlr_web_enabled` 控制是否发布预览；`wlr_web_fps`、`wlr_web_width` 和 `wlr_web_jpeg_quality` 用于调节画面更新频率、尺寸和压缩质量。网页服务的 `--data-dir` 必须与 `wlr_web_dir` 相同。预览目录位于内存文件系统，重启后会清空。

## 临时查看

在实机另一个终端运行：

```sh
python3 run/web_dashboard/server.py --host 0.0.0.0 --port 8080
```

浏览器打开 `http://192.168.2.196:8080`。服务运行时，即使 `wlr` 尚未启动，网页也会显示等待状态。若实机 IP 改变，请使用新的地址。

网页服务只提供读取接口，未设置登录认证。服务文件监听所有网卡，请只在可信局域网使用；若通过 SSH 转发访问，可把 `--host` 改为 `127.0.0.1`。

## 随开机启动网页服务

仓库中的 `run/systemd/wlr-dashboard.service` 使用实机用户 `klnormal` 和目录 `/home/klnormal/Documents/rm_vision_2027`。若实际路径不同，先修改服务文件，再安装：

```sh
sudo cp run/systemd/wlr-dashboard.service /etc/systemd/system/wlr-dashboard.service
sudo systemctl daemon-reload
sudo systemctl enable --now wlr-dashboard.service
systemctl status wlr-dashboard.service
journalctl -u wlr-dashboard.service -f
```

`wlr` 本身也需要运行；网页服务不会代替视觉程序启动相机。若端口 8080 已被占用，修改服务文件中的 `--port`，并用对应端口访问。
若 `wlr` 运行在容器中，请让网页服务使用同一容器，或将两者的预览数据目录设置为同一个共享挂载目录。

## 不接设备测试网页

`tests/wlr_web_test.cpp` 生成带装甲板框的模拟画面与状态，写入独立的 `/dev/shm/wlr_dashboard_test`，不会访问相机或云台。先运行一次数据自检，再分别启动网页服务和持续发布程序：

```sh
./run/build.sh wlr_web_test
./build/wlr_web_test --once
python3 run/web_dashboard/server.py --host 0.0.0.0 --port 8081 --data-dir /dev/shm/wlr_dashboard_test
./build/wlr_web_test
```

最后两条命令需要在两个终端运行。浏览器打开 `http://<实机 IP>:8081`，页面会标出“模拟数据”；按 Ctrl+C 停止发布。`--data-dir DIR` 可指定其他测试目录，网页服务也要使用相同目录。

## 连接真实相机测试网页

`wlr_camera_web_test` 使用 `configs/wlr.yaml` 中的海康工业相机、检测模型和网页画质参数，只读取相机，不打开云台串口。它会自动启动和停止网页服务，不需要另开终端执行 `server.py`：

```sh
./run/build.sh wlr_camera_web_test
~/.local/opt/MVS/mvs-run ./build/wlr_camera_web_test
```

浏览器打开 `http://<实机 IP>:8080`，页面会标出“真实相机测试”。网页同时显示相机取帧率、网页显示帧率和处理帧率：分别统计每秒成功读取、浏览器实际显示的新画面、完成检测处理的帧数。`wlr_web_fps` 只设置预览发布频率上限；网页每 200 毫秒取一次画面，所以网页显示帧率最高约为 5 FPS。默认预览目录是 `/dev/shm/wlr_camera_web_test_<UID>`，与 `wlr` 的正式预览及其他用户隔离。`--no-detect` 可只看相机画面，`--once` 在第一帧预览写出后退出；`--config`、`--data-dir`、`--port` 可覆盖默认配置。若 8080 已被其他网页服务占用，使用 `--port 8082`。运行用户必须能打开相机的 `/dev/bus/usb` 设备节点。

## 画面内容

网页显示原始检测结果的装甲板角点框、颜色、名称、置信度，以及处理帧率、跟踪、云台控制、开火请求和下发角度。默认 `wlr_enable_control: false` 时，跟踪和云台角度显示为未启用；这不影响检测画面。`wlr_enable_fire: false` 时网页不会改变开火状态。

`run/systemd/autoaim.service` 是视觉主程序的 systemd 单元；`run/mpc_layout.xml` 和 `run/buff_layout.xml` 是运行时查看数据的布局文件。
