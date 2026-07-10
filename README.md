# Skyfd fan V2.18

`Skyfd fan V2.18` 是给七彩虹将星 X15 AT HX23 在 Debian 13 上使用的风扇控制方案。它基于补丁版 TUXEDO 驱动的 `tuxedo_io` 设备和 Clevo WMI 接口控制风扇，不是 `it5570` / `hwmon` 控制方案。

目标硬件和系统：

- 电脑：七彩虹将星 X15 AT HX23
- 系统：Debian 13
- 控制接口：`/dev/tuxedo_io`
- 驱动路径：补丁版 `tuxedo-drivers-4.22.2-colorful`
- 实测接口名：`clevo_wmi`
- GUI：GTK3
- 可选状态栏显示：GNOME Shell extension

## 界面预览

![Skyfd fan V2.18 界面运行图](./界面运行图.png)

## 功能

- 读取 CPU/GPU 两个风扇的百分比速度。
- 手动设置双风扇同速。
- 单独设置 CPU 风扇或 GPU 风扇。
- 停止两个风扇。
- 调用 EC/BIOS 自动控制。
- GUI 支持强冷模式、最低转速限制、手动百分比调节和简单温度曲线控制。
- 可选 GNOME 顶部状态栏显示 CPU/GPU 风扇百分比。

## 安全提醒

这是直接写入 EC/风扇控制接口的方案，不是通用 Linux 风扇工具。错误的 EC 命令或不匹配的机器可能导致风扇失控、温度过高、卡死或其他硬件风险。

建议只在满足以下条件时参考：

- `tuxedo_io` 可以正常创建设备 `/dev/tuxedo_io`。
- `tuxedo-fanctl status` 能看到 `clevo_hwcheck=1`。
- 接口字符串为 `clevo_wmi` 或表现等价。
- 已确认 `W_CL_FANSPEED` 和 `W_CL_FANAUTO` 在目标机型 EC 上行为正确。

不建议在不确定 EC 型号和 WMI 接口的机器上直接运行。

## 目录说明

```text
README.md
colorful-fan-gui.c
tuxedo-fanctl.c
skyfd-fan-vitalsd.c
logo.png
界面运行图.png
applications/skyfd-fan.desktop
SkyfdFan@local/extension.js
SkyfdFan@local/metadata.json
tuxedo-drivers-4.22.2-colorful/
```

## 依赖

Debian 13 上需要大致这些包：

```bash
sudo apt install build-essential pkg-config libgtk-3-dev linux-headers-$(uname -r)
```

如果要安装桌面入口和验证 `.desktop` 文件，可以额外安装：

```bash
sudo apt install desktop-file-utils
```

## 编译

编译命令：

```bash
gcc -O2 -Wall -Wextra -o colorful-fan-gui colorful-fan-gui.c $(pkg-config --cflags --libs gtk+-3.0) -lm
gcc -O2 -Wall -Wextra -o tuxedo-fanctl tuxedo-fanctl.c
gcc -O2 -Wall -Wextra -o skyfd-fan-vitalsd skyfd-fan-vitalsd.c
```

## 运行程序总览

从源码编译后，常用运行方式如下：

```bash
# 1. 确认驱动和设备可用
sudo ./tuxedo-fanctl status

# 2. 打开图形界面
sudo -E ./colorful-fan-gui

# 3. 命令行设置双风扇 30%
sudo ./tuxedo-fanctl both 30

# 4. 命令行恢复 EC/BIOS 自动控制
sudo ./tuxedo-fanctl auto

# 5. 临时启动顶部状态栏数据导出服务
sudo systemd-run --unit=skyfd-fan-vitalsd --property=Restart=always ./skyfd-fan-vitalsd 1000
```

GUI 和命令行工具都依赖 `/dev/tuxedo_io`。如果 `status` 打不开 `/dev/tuxedo_io`，应先检查内核模块是否编译并加载成功。

## 运行界面

GUI 主界面效果：

```text
Skyfd fan V2.18
控制接口: clevo_wmi
开机自启 / 强冷模式 / 最低转速
CPU风扇 / GPU风扇 手动百分比调节
恢复BIOS控制 / 停止 / 双风扇30%
```

## 编译和加载内核模块

补丁版 TUXEDO 驱动需要针对正在运行的内核编译：

```bash
make -C /lib/modules/$(uname -r)/build M=$PWD/tuxedo-drivers-4.22.2-colorful modules
```

临时加载模块示例：

```bash
sudo modprobe led_class_multicolor sparse-keymap battery wmi
sudo insmod tuxedo-drivers-4.22.2-colorful/tuxedo_compatibility_check/tuxedo_compatibility_check.ko
sudo insmod tuxedo-drivers-4.22.2-colorful/tuxedo_keyboard.ko
sudo insmod tuxedo-drivers-4.22.2-colorful/clevo_wmi.ko
sudo insmod tuxedo-drivers-4.22.2-colorful/tuxedo_io/tuxedo_io.ko
```

检查设备：

```bash
ls -l /dev/tuxedo_io
```

如果设备不存在，命令行工具和 GUI 都不能控制风扇。

## 命令行控制

查看状态：

```bash
sudo ./tuxedo-fanctl status
```

双风扇同时 30%：

```bash
sudo ./tuxedo-fanctl both 30
```

单独设置 CPU 风扇：

```bash
sudo ./tuxedo-fanctl fan1 30
```

单独设置 GPU 风扇：

```bash
sudo ./tuxedo-fanctl fan2 30
```

停止两个风扇：

```bash
sudo ./tuxedo-fanctl stop
```

恢复 EC/BIOS 自动控制：

```bash
sudo ./tuxedo-fanctl auto
```

`auto` 调用 `W_CL_FANAUTO`，参数默认是 `0`。这不会卸载内核模块，而是把风扇控制权交回 EC/BIOS 自动策略。

## GUI 使用

直接运行：

```bash
sudo -E ./colorful-fan-gui
```

GUI 包含：

- `恢复BIOS控制`：调用 `W_CL_FANAUTO`。
- `停止`：两个风扇写入 0%。
- `双风扇30%`：两个风扇写入 30%。
- `强冷模式`：两个风扇写入 100%，取消后恢复进入强冷前的设置。
- `最低转速`：限制风扇目标值的最低百分比；开启或修改数值时，会立即把低于阈值的风扇抬到该阈值。
- `CPU风扇/GPU风扇`：手动百分比滑条。
- `CPU智能开关/GPU智能开关`：按温度曲线自动写入目标百分比。

关闭 GUI 时会自动调用一次 `W_CL_FANAUTO`，也就是尽量恢复 EC/BIOS 自动控制。这是安全取向的设计，避免 GUI 退出后仍长期保持手动风扇状态。

## 菜单入口

桌面入口文件：

```text
applications/skyfd-fan.desktop
```

安装示例：

```bash
mkdir -p ~/.local/share/applications
cp applications/skyfd-fan.desktop ~/.local/share/applications/skyfd-fan.desktop
update-desktop-database ~/.local/share/applications
```

菜单启动使用 `pkexec` 获取 root 权限。

## GNOME 顶部状态栏显示

`skyfd-fan-vitalsd` 是只读状态导出程序。它读取 `/dev/tuxedo_io`，把风扇百分比写到：

```text
/run/skyfd-fan-vitals/cpu_fan
/run/skyfd-fan-vitals/gpu_fan
```

临时运行：

```bash
sudo systemd-run --unit=skyfd-fan-vitalsd --property=Restart=always ./skyfd-fan-vitalsd 1000
```

安装 GNOME 扩展：

```bash
mkdir -p ~/.local/share/gnome-shell/extensions
cp -r SkyfdFan@local ~/.local/share/gnome-shell/extensions/
gnome-extensions enable SkyfdFan@local
```

## 本方案可参考的部分

其他机器可以参考这些思路，但不能直接照抄 EC 命令：

- 使用补丁版 TUXEDO `clevo_wmi` 让 `/dev/tuxedo_io` 暴露可用 ioctl。
- 用 `R_CL_FANINFO1` 和 `R_CL_FANINFO2` 读取两个风扇 PWM。
- 用 `W_CL_FANSPEED` 写入两个风扇 PWM。
- 用 `W_CL_FANAUTO` 交回 EC/BIOS 自动控制。
- 用一个只读 daemon 写 `/run/...`，再让 GNOME 扩展读取显示。
- GUI 控制逻辑和驱动控制逻辑分离，避免把界面参考项目里的错误硬件逻辑带进来。

如果机器不是七彩虹将星 X15 AT HX23，或者 `tuxedo-fanctl status` 不能确认 `clevo_wmi` 可用，应先做只读检测，不要直接写风扇。
