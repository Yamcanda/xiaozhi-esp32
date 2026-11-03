# StopWatch

-----------
## hardware

* MCU:ESP32-S3
    * Flash: 16MiB
    * PSRAM: 8MiB
    * SYS_I2C/I2C1
        * SCL -- G48
        * SCA -- G47
* PMIC: M5PM1@0x6E
    * Interface: SYS_I2C
* IO Expander: M5IOE1@0x4F
    * Interface: SYS_I2C
* Power
    * Charge Enable -- M5PM1_CHG_EN_PP
    * Charge State -- M5PM1_G2
    * Charge Current Prog -- M5PM1_G3
    * Motor -- M5IOE1_G9
    * Ext output -- M5PM1_BOOST5V_EN_PP
    * Ext output voltage -- M5PM1_5VOUT_ADC_IN
* Display
    * Power -- M5IO1_G8
    * Interface: QSPI
    * Driver: CO5300
    * Resolution: 466x466
    * 圆形显示屏 1.75 Inch Amoled
    * Pin Map
        * RST      -- M5IOE1_G5
        * TE       -- G38
        * QSPI_CS  -- G39
        * QSPI_SCK -- G40
        * QSPI_D0  -- G41
        * QSPI_D1  -- G42
        * QSPI_D2  -- G46
        * QSPI_D3  -- G45
* CTP: CST820B@0x15
    * RST -- M5IOE1_G4
    * INT -- G13
    * Interface: SYS_I2C
* Audio
    * Power -- M5IOE1_G3
    * CODEC: ES8311@0x18
        * Contral Interface: SYS_I2C
        * Data Interface:
            * I2S_MCLK -- G18
            * I2S_BCLK -- G17
            * I2S_LRCK -- G15
            * I2S_DIN  -- G21
            * I2S_DOUT -- G16
    * PA -- M5IOE1_G10
* Button
    * Btuuon1 - G1
    * Button2 - G2
* RTC: RX8130CE@0x32
    * Interface: SYS_I2C
* Grove
    * GND
    * 5V
    * G10
    * G11

-----------
## 快速构建

推荐使用 build 脚本生成完整固件包：

```bash
python scripts/build.py m5stack-stopwatch --name m5stack-stopwatch --zip
```

生成的固件压缩包位于：

```text
releases/v2.2.6_m5stack-stopwatch.zip
```

-----------
## 蓝牙遥控构建变体（实验性）

> 尚未完成安全验证，不建议用于实际控制。清除配对为依赖 IDF 6.1 私有存储
> 布局的尽力恢复操作，后台连接、配对与停止边界仍需在真机上验证。

`m5stack-stopwatch-remote` 在本地应用的基础上增加 BLE HID 遥控，使用热点配网；
它与现有 BluFi 配网实现互斥，不影响原有构建变体。

```bash
python scripts/build.py m5stack/stopwatch --name m5stack-stopwatch-remote --language zh-CN --zip
```

`--language zh-CN` 选择固件公共语言和中文唤醒词；本地应用中硬编码的英文
界面不会因此自动翻译。

在 Home 打开 BLE Remote，点击 Pair 后在电脑或手机的蓝牙设置中配对；新设备
配对窗口计划持续 60 秒。点击模式切换区或双击物理 B 键，按 PPT、媒体、滑动
的顺序循环；物理 A/B 键在各模式中的功能如下：

「设备设置」中的触觉反馈开关默认关闭；开启后，PPT、媒体和滑动控制在本地
接受命令时可请求短震，屏幕按钮和对应的物理键均适用。开关仅在本次启动内保留，
重新进入页面不重置，设备重启后恢复关闭；关闭时会请求取消已有遥控短震，
不影响闹钟。震动不代表主机已收到或执行命令，闹钟振动优先，短时间内的反馈
可能合并或被丢弃。

马达经 I2C 扩展器控制，软件会检查写入结果并在故障时尽力重试关闭，但 I2C
卡死、硬件或固件故障时无法保证马达及时关闭；寄存器回读成功也不能证明马达
物理断电。发生持续震动时请关闭或断开设备电源。此限制同样影响报警振动。

- **PPT**：A/B 分别发送键盘左/右方向键，用于上一页/下一页。
- **媒体**：A/B 分别控制上一曲/下一曲；屏幕上另有播放/暂停和音量按钮。
- **滑动（实验性）**：A/B 及屏幕上/下按钮发送单指绝对触屏滑动；方向表示
  **手指移动方向**，即上为屏幕中下向中上，下为反向。屏幕的暂停按钮发送
  中心点按，而不是媒体暂停，是否暂停由当前应用决定。
  触摸报告逻辑坐标为 0–32767、顶部为 0：上滑从 (16384, 18022) 到
  (16384, 11468)，即约从 55% 到 35%，下滑反向，点按 (16384, 16384)。
  该候选参考手指实测的屏幕底部 0%、顶部 100% 坐标从 45% 到 65%；手机对
  逻辑坐标的映射不保证与该实测一致。十个等距线性移动点每步请求延时 10 ms，
  名义合计 100 ms，到达末点后立即尝试释放；在 100 Hz tick 配置下每次请求
  1 个 tick。中心点按计划保持 30 ms。此前实测 45% 跨度、每步 20 ms 会
  移动后回弹，与原 60% 跨度、每步 30 ms 表现差不多。本候选保持约 20% 的
  逻辑跨度；这只是本机请求时序，并非主机实时接收时序，不能保证主机侧滑动
  速度的上限或下限。
  tick 相位、任务调度和蓝牙传输等均会影响实际时序，手机端实际收到报告的
  时序未知，无线时序没有实时保证；实际落点取决于主机映射、屏幕方向和窗口。
  新轨迹的实机表现未知，能否改善 OnePlus 7
  微信视频号偶发滑动不到位或回弹尚待真机验证，不保证每次成功或适用于其他应用。
  Android 对外接 HID
  触屏有默认支持，但需要正确的显示映射，各厂商和应用不保证；不能假定 iPhone
  支持通用外接 digitizer 触屏，不能保证识别、点击或滑动效果。
  连接状态只说明任一 HID 报告已订阅；触屏需独立订阅其报告，页面就绪提示也
  只是本机瞬时状态，不保证主机识别或命令送达。

触屏使用 Digitizers Touch Screen / Finger 描述符和 Input Report ID 3：1 位 Tip
Switch、7 位常量填充、8 位 Contact Identifier（逻辑范围 0–1，单指固定为 0），
以及各 16 位小端 X/Y（逻辑范围 0–32767）。一次手势的按下、移动和显式抬起
均使用同一 ID；触屏 GATT Report 特征的通知和空闲读取均为 6 字节，不包含
Report ID，ID 和输入类型由 Report Reference 提供。此实验未声明 Contact Count
或 Contact Count Maximum feature；增加 Contact Identifier 是针对 Android 12
所用 Linux generic multitouch 映射的尝试，并不能证明手机会订阅、接受此报告
或正确映射触点，也不能据此判断此前未订阅的原因。不同 Android 厂商内核及输入
栈可能有额外要求，必须分别在目标设备和应用上验证。

双键长按返回 Home。

普通离开页面会禁用新的页面操作并撤销配对窗口，但已建立的连接以及面向已配对
设备的广播可在后台保留，以便重新进入；这可能影响隐私和功耗。离开前已提交的
按键或触摸可能在离开后送达；切换模式、离开页面或 Stop 后，已提交的滑动
在原连接仍然加密且触摸订阅有效时继续余下轨迹并尽力释放，以减少
被误判为静止点按的机会。滑动最多还有十次移动、名义合计 100 ms 的请求延时
（另有释放重试）；这是有界的计划延时，并非实际耗时上限，任务调度和蓝牙调用
没有实时保证，也不保证报告送达，Stop 不是无线发送屏障。
链路失效或发送失败
仍可能使手势不完整；触屏订阅或挂起状态在帧间关闭后即使恢复也会封锁原链路、
请求断开，不继续移动或释放，不能保证主机收到释放或不会将其识别为点击。释放失败时
封锁连接并重试断开。队列有界，单个触摸手势作为一个命令提交，避免部分入队。
已获准的配对过程也可能在后台完成。窗口关闭时若拒绝
未知连接的断链请求失败，对端发起的配对也可能继续；相关安全边界尚未完成真机
验证。另外，连接断开并迅速复用同一连接句柄时，存在旧按键或触摸发往新连接且
未释放的竞态风险，可能导致主机输入卡住；在解决并完成验证之前不要用于实际控制。
升级或故障等情况下会终止遥控，终止后需重启设备才能再次启用。
该版本采用 Just Works 加密配对，**不能防护配对过程中的
中间人攻击**；仅在可信环境配对。
不同操作系统和应用支持的媒体控制可能不同。

### 更换 HID 描述符后重新配对

本次触屏报告新增 Contact Identifier 并改变报告长度和 HID 描述符；手机可能缓存
旧的 GATT/HID 数据。测试前请在
手机蓝牙设置中忘记旧的 Stopwatch Remote，并按下节手动清除设备端配对、重启并
确认清除成功，然后重新配对。固件不会自动清除配对；只重连或只重启不足以排除
缓存。不同系统的缓存策略不一，即使重新配对也不能保证刷新或支持触屏。

### 触屏订阅诊断

连接设备串口并使用 `idf.py -p PORT monitor` 查看日志（将 `PORT` 换成实际串口；
退出 monitor 使用 Ctrl+]）。在日志中查找 `StopwatchBleRemote`：`SUBSCRIBE` 行
标明 `report`（keyboard/consumer/touch）、`notify`、`reason`（WRITE/TERM/RESTORE
或 OTHER）及订阅 `mask`（keyboard=1、consumer=2、touch=4）。每个报告类别
最多每秒记录一次，间隔内的变化会被省略；只记录当前连接且识别到的报告。
这些是事件样本，末态可能被省略，不会自动补记最终状态。
操作触屏按键时，`Touch action snapshot` 最多每 5 秒输出一次（`accepted=1` 表示
入队成功，`accepted=0` 表示被拒绝），包含页面、工作线程、连接状态、安全、挂起、
订阅掩码和队列等近似瞬时快照；订阅日志被节流省略时，等待 5 秒后操作一次触屏
按键可触发当前快照。并发变化或排队竞争可能使快照与实际拒绝原因不一致，
周期性刷新就绪状态本身不会打印。
这些新增诊断不记录蓝牙地址、句柄、坐标、按键码或密钥，也不改变权限门控。
订阅、入队或通知调用成功均不等于主机实际收到、识别手势或支持该设备；日志
可能受构建日志级别和串口采集影响。分享完整串口日志之前仍应自行检查其他模块
是否包含敏感信息。

### 手机忘记配对后无法重新配对

普通的 **Pair** 只开启配对窗口，不会删除任何已保存的配对信息。若手机忘记了
Stopwatch Remote，而手表仍保留旧密钥，重启手表也不会清除该密钥；对端发起
重复配对时固件会拒绝替换。页面若显示「重复配对被拒绝」，只说明收到了重复
配对请求，并不能证明请求确实来自原手机。这个提示在本次开机内保留，成功建立
加密且已配对的连接后消失；其他配对失败不一定触发此提示。

在 BLE Remote 的「设备设置」选择「清除所有配对」，阅读提示后再次确认。
操作会先保存清除意图并停用本次启动的 BLE；显示「请重启设备以清除」后手动
重启，再打开 BLE Remote 查看结果（成功提示只保留在完成恢复的本次开机内）。
所有保存在本机 NimBLE 中的蓝牙配对及隐私
数据都会受影响，而不只是当前主机；须在所有受影响的手机或电脑上删除旧的
Stopwatch Remote，再在可信环境重新配对。断开由重启完成，不是点击时立即确认
完成。如果提示失败，不要假设已经断开或删除；重启后检查结果，未完成会重试。

这是尽力恢复，不是事务：它在 BLE 初始化前用 NVS API 清空 IDF 6.1 当前私有的
`nimble_bond` 命名空间，并检查操作结果和命名空间是否为空；启动恢复时出错会
禁止 BLE 启动。仅在 ESP-IDF 6.1 启用该操作，其他版本不提供清除按钮。
NVS 的删除是逻辑删除，不是对原始闪存的安全擦除，旧密钥数据可能仍可恢复。
意图和清除结果不是原子的，掉电、NVS 损坏或 SDK/OTA 改变布局
时无法保证完成或正确恢复。此操作不主动擦除整个 NVS 或其他命名空间，但现有
主程序的 NVS 初始化在特定错误时会擦除整个分区，因此不能绝对保证 Wi-Fi 等
数据保留。请事先备份重要设置，不要为恢复配对盲目擦除 NVS 或重新烧录合并镜像。

合并镜像从 `0x0` 烧录，包含分区表和 OTA 选择数据，且镜像中覆盖 NVS 的区段
是填充数据；烧录前请备份重要设置和数据，勿假定原有配网或配对记录会保留。

-----------
## 手动配置

配置编译目标：

```bash
idf.py set-target esp32s3
```

打开配置菜单：

```bash
idf.py menuconfig
```

选择板卡：

```text
Xiaozhi Assistant -> Board Type -> M5Stack StopWatch
```

配置 Flash 大小：

```text
Serial flasher config -> Flash size -> 16 MB
```

配置分区表：

```text
Partition Table -> Custom partition CSV file -> partitions/v2/16m.csv
```

配置 PSRAM：

```text
Component config -> ESP PSRAM -> Support for external, SPI-connected RAM -> Select
Component config -> ESP PSRAM -> SPI RAM config -> Mode (QUAD/OCT) -> Octal Mode PSRAM
Component config -> ESP PSRAM -> SPI RAM config -> Set RAM clock speed -> 80MHz clock speed
```

配置唤醒词实现方式：

```text
Xiaozhi Assistant -> Wake Word Implementation Type -> Wakenet model with AFE
```

编译：

```bash
idf.py build
```

## 合并固件

手动构建后，可使用以下命令合并烧录固件：

```bash
esptool.py --chip esp32s3 merge_bin \
    --flash_mode dio \
    --flash_freq 80m \
    --flash_size 16MB \
    0x0 build/bootloader/bootloader.bin \
    0x8000 build/partition_table/partition-table.bin \
    0xd000 build/ota_data_initial.bin \
    0x20000 build/xiaozhi.bin \
    0x800000 build/generated_assets.bin \
    -o M5Stack-StopWatch-XiaoZhi-v2.2.6_0x00.bin
```

烧录合并后的固件：

```bash
esptool.py -b 1500000 write_flash -z 0 M5Stack-StopWatch-XiaoZhi-v2.2.6_0x00.bin
```
