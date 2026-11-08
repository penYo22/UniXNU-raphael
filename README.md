# UniXNU-raphael

Redmi K20 Pro（`raphael`，SM8150）的 UniXNU 引导镜像构建产物。

这份仓库目前**只放可刷的产物**，不含源码。目标是让引导链先稳定下来：
从 `fastboot boot` 一路走到 UniXNU 菜单，屏幕上不再出现白/红全屏。

## 本次修复

`SiliciumPkg/Sec/Sec.c` 里的 bring-up 标记（`RAPHAEL_BRINGUP_MARKERS`）默认关闭。
它原本会在控制台起来之前把整块面板依次刷成白、红、黑，每色停 300 ms，
所以每次开机都要闪一下。关掉之后开机直接进 DXE 控制台日志，画面干净。

同一份镜像里还关掉了两处只用于 bring-up 的脚手架：

- `RAPHAEL_STORAGE_REPORT`（BootManager 里的存储诊断报告，会故意冻屏 300 秒等待拍照）
- 自研的 `RaphaelUfsDxe`（还在调试，会复位机器；这一版回退到厂商 `UFSDxe`）

菜单标题也改回了项目名：payload 卷里 `EFI/UniXNU/unixnu.toml` 的 `[ui] title`
从 `"Redmi K20 Pro"` 改回内置默认值 `"UniXNU"`。`Ui.c` 里只有 title 与 `UniXNU`
不同时才会在 logo 下面再画一行像素标题，所以现在顶部只剩 logo 上的 UniXNU 字样。

## 验证

刷入后实际开机画面（`fastboot boot boot.img`，面板上不再出现白/红全屏）：

![UniXNU 菜单](https://github.com/penYo22/UniXNU-raphael/releases/download/boot-20261108/menu-raphael.jpg)

能看到的：顶部只有 logo 上的 `UniXNU` 字样（`[ui] title` 用的是内置默认值，
`Ui.c` 里只有 title 与 `UniXNU` 不同时才额外画一行像素标题，所以这里不再有多余的大字）、
配置 `\EFI\UniXNU\unixnu.toml` 读取成功、
`Restart / Power off / Tools / Return to firmware` 四项、`Up/Down: select`、`Enter: boot`、
`1-9: boot entry`、`Esc: stop timer`，以及 `drivers 0 loaded / 0 failed`、`acpi 0`。

图上那两行 `UsbConfigController: Failed to connect UcsbConfig protocol peripheral handle`
和 `UsbController Failed Not Found` 是 `RAPHAEL_NO_LATE_VENDOR_DXE` 摘掉 USB 相关 DXE
之后的正常副作用，不影响菜单操作。

## 产物

| 文件 | 说明 |
|---|---|
| `boot.img` | 完整引导镜像：BootShim + `SILICIUM_UEFI.fd` + DTB + 32 MiB payload 卷 |
| `SILICIUM_UEFI.fd` | Mu-Silicium UEFI 固件卷（0x300000，基址 `0x9FC00000`） |
| `SHA256SUMS` | 上面两个文件的校验和 |

## 刷入

```sh
# 只引导一次，不写分区（推荐先这样验证）
fastboot boot boot.img

# 确认没问题再写进 boot 分区
fastboot flash boot boot.img
```

`boot.img` 头部是 `header_version=1`、`page_size=2048`。

## 当前状态

能走通的部分：

- BootShim → Mu-Silicium UEFI → DXE 派发 → BDS → **UniXNU 菜单**
- 菜单能从 payload 的 FAT 卷读到 `\EFI\UniXNU\unixnu.toml`
- ACPI 找到 RSDT，音量键可以在菜单里上下选择

还不能的部分：

- **UFS 没有块设备。** 厂商 `UFSDxe` 在 `UfsSmmuConfigForOtherBootDev()` 返回
  `EFI_DEVICE_ERROR`，打印 `Config failed, status 0x7` 后直接退出，从不碰控制器。
  实测交接态是完好的（`CAP 0x1507031F VER 0x300 HCS 0x10F HCE 1 UTRLDBR 0 UTRLRSR 1`），
  所以自研驱动走"只接管 UTRLBA"的路线，目前仍在调试。
- **没有内核。** payload 卷里只有 `unixnu.toml`，没有 `Payloads/kernel.macho`，
  所以菜单里没有可启动的 `xnu` 项。链路跑完后会自动回安卓，这是预期行为。

## 构建

```sh
cd ~/unixnu
./unixnu firmware -D ~/UniXNU-raphael --uefi ~/uefi-raphael
./unixnu bootimg --uefi ~/uefi-raphael \
  --dtb ~/UniXNU-raphael/evidence/raphael-firmware.dtb \
  --ramdisk payload-bringup.img -o out/boot.img
```

## 踩过的坑

1. **固件卷的文件清单来自 `DXE.inc`，不是 `APRIORI.inc`。**
   `APRIORI DXE { }` 只提供派发顺序；只写在那里的模块不会进 FV，连 GenFfs 都不跑。
2. **`Build/.../FV/` 会复用旧清单。** 改完 FDF 后 `FVMAIN.inf` 可能还是上一次的，
   表现为"改了没生效"。每次先 `rm -rf Build/raphaelPkg/DEBUG_CLANGPDB/FV`。
3. **`Print()` 在 `ConSplitterDxe` 之前会断言死掉**（`UefiLibPrint.c(53): Console != NULL`）。
4. **`gDxeCoreST->ConOut` 不是活控制台。** DxeCore 自己的日志靠 `DEBUG()`，
   这个平台的 `DebugLib` 是 `BaseDebugLibSerialPort` + `FrameBufferSerialPortLib`，
   直接写帧缓冲，光标存在帧缓冲区域末尾，全模块共享。
5. **断电（黑屏）≠ 复位。** SM8150 受控关机拉低 PS_HOLD，屏幕和 CPU 一起没电；
   冻结则文字留在屏上。判断死机位置时这是唯一的区分手段。
