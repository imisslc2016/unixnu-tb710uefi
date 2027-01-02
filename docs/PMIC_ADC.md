# PM8550B ADC5 采样

菜单用 ADC5 检查开机和接线重启时的 USB 供电，3 秒倒计时结束后由 ADSP 重新查询 USB 在线状态。ADSP 工作时不再通过 ADC5 查询供电。未启动 ADSP 时，电池 DXE 可根据电池电压估算百分比，顶栏用 `~` 标出。普通菜单和[关机充电页](MENU_CONFIG.md#关机充电页面)建立 ADSP 会话后，电量、PD 类型和功率均来自 GLINK 回包，串口诊断也不再调用电池 DXE 采样。ADC5 电压本身无法确认协商结果。

## 通道与换算

[共用采样代码](../Platform/Lenovo/tb710fuPkg/Include/Library/Tb710fuAdc5.h)使用 PMK8550 的 SDAM0（SID 0，地址 `0x9000`）发起 CH0 立即转换，目标为 PM8550B（SID 7）。不占用热监测用的 SDAM1。下表中 `uV(code) = floor(code × 1875000 / 0x70E4)`。

| 输入 | 通道 | 本机固件的换算 |
| --- | --- | --- |
| USB_SNS_V_16 | `0x11` | 绝对校准，`Vusb_µV = uV(code) × 16` |
| IIN_SMB | `0x19` | 绝对校准，`Iin_µA = floor(uV(code) × 4100 / 1280)` |
| VBAT_SNS_CHGR | `0x94` | 保留板级配置，`Vbat_mV = floor(code × 1875 × 6 / 32768)` |
| VBAT_SNS_QBG | `0x8F` | 充电器侧读取失败、全零或全一时的备选，沿用 VBAT 换算 |

菜单进入充电前要求当次 USB 电压在 4–22 V 内。[电池驱动](../Platform/Lenovo/tb710fuPkg/Drivers/Tb710fuBatteryDxe/Tb710fuBatteryDxe.c)仅接受 2500–5200 mV 的 VBAT 估值，按电压曲线估算百分比。输入功率估值为 `floor(Vusb_µV × Iin_µA / 10^9)` mW，任一通道无效或结果超过 200000 mW 时报告不可用。不要把这些板级比例直接套用到其他机型。

## 为什么要读两遍

切换通道后首笔转换可能仍带有上一通道的读数。菜单和电池驱动都丢弃第一笔，只在两笔转换和清除均成功后返回第二笔。顶栏可短暂保留电量和电压，充电入口、充电标志和功率不沿用上次的读数。

1. 等待 `HS` 就绪、`CONV_REQ` 归零。如果 CH0 已有旧结果，先清除并确认完成位归零。
2. 每次转换重写 `0x4F` 至 `0x55` 的配置，使用 `PERPH_CH=0x80` 和立即转换，向 `0xE5` 写 1。
3. 检查 `0x46` 的故障位和 `0x4A` 的 CH0 完成位。读取 `0x5C` 和 `0x5D` 的小端结果。遇到故障时用 `0x4E` 应答并拒绝本轮结果。
4. 向 `0x4B` 写 1、`0x50` 写 0、`0xE5` 写 1。等待请求被处理并确认 CH0 完成位清零。首笔完成后从第 2 步再次转换。
5. 绝对校准路径确认请求通道空闲后，恢复 `0x52`、`0x53`、`0x55` 中本次调整的位。无法确认空闲或恢复失败时拒绝本轮数据。

握手和清除各限时 15 ms，转换每笔限时 50 ms，另计 SPMI 访问时间。模拟用例见 [test_charge_adc.c](../Scripts/test_charge_adc.c)。寄存器和时序参考 [Linux ADC5 Gen3 驱动](https://github.com/torvalds/linux/blob/master/drivers/iio/adc/qcom-spmi-adc5-gen3.c)和[寄存器定义](https://github.com/torvalds/linux/blob/master/include/linux/iio/adc/qcom-adc5-gen3-common.h)。
