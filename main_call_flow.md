# ad9371 `main()` 函数调用流程图

> **入口说明**：本工程没有 `main.c`，真实的入口是 `projects/ad9371/src/app/headless.c:55` 的 `main()`
> （`CMakeLists.txt` 把 `src/app/headless.c` 指定为 `ad9371` 可执行文件的源文件）。
>
> **器件说明**：需求里的 “AD9009” 在 no-OS 仓库中不存在（无任何 `ad9009` 引用）；本工程使用的射频收发芯片是
> **AD9371**（ADI 内部代号 **Mykonos**，驱动 API 前缀 `MYKONOS_`）。阶段 ③ 即 AD9371 初始化。
>
> **图例**：实线 `-->` = 主流程顺序；虚线 `-.->` = 函数内部调用；括号内 `:行号` 对应 `src/app/headless.c`。
>
> 配套文件：`analysis/main.c`（剥离后的阅读版 main）、`analysis/call_tree.svg`（完整调用树）、
> `analysis/main_call_flow.html`（浏览器直接打开的流程图页）。

---

## 1. 四阶段总览

```mermaid
flowchart TD
    M(["main() · headless.c:55"]) --> C0["Xil_ICacheEnable() / Xil_DCacheEnable()"]
    C0 --> A

    subgraph S1["阶段 ① SPI / GPIO 平台初始化"]
        direction TB
        A["platform_init() · common.c:42"] --> A1["no_os_gpio_get() ×3<br/>AD9371_RESET_B / AD9528_RESET_B / AD9528_SYSREF_REQ"]
        A --> A2["no_os_spi_init(&spi_ad_desc, &spi_param)<br/>SPI Mode 0 · CS = AD9371_CS · 2 MHz"] --> A3["CMB_SPIWriteByte / CMB_SPIReadByte / CMB_SPIWriteField<br/>→ no_os_spi_write_and_read()（两片芯片共用）"]
    end

    A --> B

    subgraph S2["阶段 ② AD9528 时钟芯片 + FPGA 时钟 / JESD204 IP / SERDES"]
        direction TB
        B["AD9528_resetDevice() · :296"] --> B1["AD9528_initDeviceDataStruct() · :303<br/>VCXO 122.88 MHz → 输出 122.88 MHz"]
        B1 --> B2["AD9528_initialize() · :314<br/>写全部 SPI 寄存器 + 轮询 PLL1/PLL2 锁定"]
        B2 --> B3["axi_clkgen_init() ×3 → axi_clkgen_set_rate() ×3 · :371-399<br/>rx / tx / rx_os = lane_rate / 40"]
        B3 --> B4["axi_jesd204_rx_init_legacy() / axi_jesd204_tx_init_legacy()<br/>axi_jesd204_rx_init_legacy(rx_os) · :405-415<br/>JESD204 IP 核参数初始化（链路未启动）"]
        B4 --> B5["adxcvr_init() ×3 · :422-434<br/>SERDES 收发器：rx / tx / rx_os"]
    end

    B5 --> C

    subgraph S3["阶段 ③ AD9371（Mykonos）射频芯片初始化"]
        direction TB
        C["MYKONOS_resetDevice(&mykDevice) · :443"] --> C1["MYKONOS_initialize(&mykDevice) · :448<br/>校验结构/Profile → SPI 设置 → 数字时钟 →<br/>等 CLKPLL → AGC 初始化 → 进入 Alert"]
        C1 --> C2["MYKONOS_checkPllsLockStatus() · :457"]
        C2 --> C3["MCS 多片同步 · :467-489<br/>enableMultichipSync(1) → AD9528_requestSysref ×4 → enableMultichipSync(0)"]
        C3 --> C4["MYKONOS_initArm() · :505<br/>→ initSubRegisterTables()：FIR / 增益表 /<br/>Serializer / Framer / Deserializer / Deframer"]
        C4 --> C5["MYKONOS_loadArmFromBinary(firmware_Mykonos_M3_bin) · :510"]
        C5 --> C6["MYKONOS_setRfPllFrequency(RX_PLL / TX_PLL / SNIFFER_PLL) ×3 · :530-543<br/>no_os_mdelay(200) → MYKONOS_checkPllsLockStatus()"]
        C6 --> C7["GPIO 配置 · 手动增益 / 衰减初值 · :569-653"]
        C7 --> C8["MYKONOS_runInitCals(initCalMask) → MYKONOS_waitInitCals(60000) · :662-668"]
    end

    C8 --> D

    subgraph S4["阶段 ④ JESD204B 链路启动（link bring-up）"]
        direction TB
        D["4.1  enableSysrefToRxFramer(1) · enableSysrefToObsRxFramer(1)<br/>enableSysrefToDeframer(0) · MYKONOS_resetDeframer() · :719-741"]
        D --> D1["4.2  adxcvr_clk_enable(tx_adxcvr) · axi_jesd204_tx_lane_clk_enable(tx_jesd)<br/>MYKONOS_enableSysrefToDeframer(1) · :747-755"]
        D1 --> D2["4.3  AD9528_requestSysref(1) + mdelay(1) · :766<br/>SYSREF → Rx / ObsRx Framer 开始发 CGS"]
        D2 --> D3["4.4  adxcvr_clk_enable(rx_adxcvr / rx_os_adxcvr)<br/>axi_jesd204_rx_lane_clk_enable(rx_jesd / rx_os_jesd) · :774-788"]
        D3 --> D4["4.5  AD9528_requestSysref(1) ×2 · :791-794<br/>mdelay(1) / mdelay(5) → ILAS"]
        D4 --> D5["4.6  状态检查 · :800-822<br/>readRxFramerStatus = 0x3E · readOrxFramerStatus = 0x3E<br/>readDeframerStatus = 0x28"]
        D5 --> D6["4.7  MYKONOS_enableTrackingCals(trackingCalMask) · MYKONOS_radioOn() · :829-840<br/>setObsRxPathSource(OBS_RXOFF → OBS_INTERNALCALS)"]
        D6 --> D7["4.8  axi_jesd204_rx_watchdog ×2 · mdelay(1000)<br/>axi_jesd204_rx/tx_status_read + laneinfo_read · :857-869"]
        D7 --> D8["4.9  axi_dac_init(&tx_dac) · axi_adc_init(&rx_adc / &rx_obs_adc) · :872-883"]
        D8 --> D9["[DMA_EXAMPLE] 或 [IIO_SUPPORT] 数据通路 · :892-1112"]
    end

    D9 --> E["printf Done · return 0"]
    E -.-> ERR["任一阶段失败: goto error_N<br/>逆序 remove：mykonos → xcvr → jesd → clkgen → SPI<br/>return -1"]
```

---

## 2. 阶段 ② 细节：AD9528 + FPGA 侧时钟 / JESD204 IP / SERDES

```mermaid
flowchart TD
    B0["阶段 ② 开始 · :296"] --> R["AD9528_resetDevice(&clockAD9528_) · :296"]
    R -.-> RH["CMB_hardReset(AD9528_CS)<br/>GPIO 翻转 AD9528 RESETB：1 → 0 → 1"]
    R --> DS["AD9528_initDeviceDataStruct() · :303<br/>VCXO 122.88 MHz · REF 30.72 MHz · 输出 122.88 MHz"]
    DS --> I["AD9528_initialize() · :314"]
    I -.-> I1["AD9528_setSpiSettings()<br/>4-wire · MSB first · 16-bit 指令"]
    I -.-> I2["CMB_SPIWriteByte() ×N<br/>PLL1 / PLL2 / SYSREF / 14 路输出寄存器<br/>+ CMB_SPIWriteByte(IO_UPDATE, 0x01)"]
    I -.-> I3["轮询 CMB_SPIReadByte(STATUS_READBACK0)<br/>(reg508 & 0x27) == 0x27 → PLL1+PLL2 锁定<br/>CMB_hasTimeoutExpired()，超时 1000 ms"]
    I --> CG["axi_clkgen_init(&rx/tx/rx_os_clkgen) ×3 · :371-381<br/>axi_clkgen_set_rate(..., lane_rate/40) ×3 · :387-399"]
    CG -.-> CGN["ALTERA_PLATFORM 时改为<br/>altera_a10_fpll_init / set_rate / enable"]
    CG --> J["JESD204 IP 核参数初始化（仅配置，链路未启动）· :405-415<br/>axi_jesd204_rx_init_legacy(&rx_jesd)<br/>axi_jesd204_tx_init_legacy(&tx_jesd)<br/>axi_jesd204_rx_init_legacy(&rx_os_jesd)"]
    J --> X["adxcvr_init() ×3 · :422-434<br/>rx_adxcvr / tx_adxcvr / rx_os_adxcvr"]
    X --> N["阶段 ③ 开始 · :443"]
```

---

## 3. 阶段 ③ 细节：AD9371（Mykonos）初始化

```mermaid
flowchart TD
    R["MYKONOS_resetDevice(&mykDevice) · :443"] -.-> RH["CMB_hardReset(AD9371_CS)<br/>GPIO 翻转 AD9371 RESETB：1 → 0 → 1"]
    R --> I["MYKONOS_initialize(&mykDevice) · :448"]
    I -.-> I1["MYKONOS_verifyDeviceDataStructure()<br/>MYKONOS_verifyProfiles()"]
    I -.-> I2["MYKONOS_setSpiSettings()<br/>3/4-wire · MSB first · 长指令字"]
    I -.-> I3["MYKONOS_initDigitalClocks()<br/>+ 时钟 / Profile / SYNCB pad 寄存器写入"]
    I -.-> I4["MYKONOS_waitForEvent(CLKPLLCP)<br/>MYKONOS_waitForEvent(CLKPLL_LOCK)"]
    I -.-> I5["MYKONOS_setTxPfirSyncClk()<br/>MYKONOS_setRxPfirSyncClk()"]
    I -.-> I6["MYKONOS_setupRxAgc() → setRxGainControlMode(MGC)<br/>MYKONOS_setupObsRxAgc() → setObsRxGainControlMode(MGC)"]
    I -.-> I7["写 ENSM_CONFIG_7_0 = 0x05 → Alert 状态"]
    I --> P["MYKONOS_checkPllsLockStatus(&mykDevice, &pllLockStatus) · :457<br/>bit0 = CLKPLL locked"]
    P --> M1["MYKONOS_enableMultichipSync(enable=1) · :467"]
    M1 --> M2["AD9528_requestSysref(1) ×4，每次 no_os_mdelay(1) · :475-482<br/>至少 3 个 SYSREF 脉冲"]
    M2 -.-> M2a["CMB_SPIWriteField(SYSREF_CTRL4, 1)<br/>CMB_SPIWriteByte(IO_UPDATE, 0x01)"]
    M2 --> M3["MYKONOS_enableMultichipSync(enable=0) · :488<br/>检查 (mcsStatus & 0x0B) == 0x0B → MCS successful"]
    M3 --> A["MYKONOS_initArm(&mykDevice) · :505"]
    A -.-> A1["MYKONOS_initSubRegisterTables() · mykonos.c:1378"]
    A1 -.-> A1a["MYKONOS_programFir() ×4<br/>TX1TX2 / RX1RX2 / OBSRX_B / OBSRX_A"]
    A1 -.-> A1b["MYKONOS_programRxGainTable() ×4<br/>RX / SNRX / ORX / LOOPBACK"]
    A1 -.-> A1c["MYKONOS_setupSerializers() · MYKONOS_setupDeserializers()"]
    A1 -.-> A1d["MYKONOS_setupJesd204bFramer()<br/>MYKONOS_setupJesd204bObsRxFramer()<br/>MYKONOS_setupJesd204bDeframer()<br/>JESD204B 链路参数在此写入芯片"]
    A1 -.-> A1e["setRx1/2ManualGain() · setObsRxManualGain() ×5<br/>setTx1/2Attenuation()"]
    A -.-> A2["MYKONOS_writeArmProfile() · MYKONOS_loadAdcProfiles()"]
    A --> L["MYKONOS_loadArmFromBinary() · :510<br/>firmware_Mykonos_M3_bin"]
    L -.-> L1["MYKONOS_writeArmMem() → MYKONOS_verifyArmChecksum()<br/>→ MYKONOS_checkArmState(MYK_ARM_READY)<br/>→ setArmGpioPins() / setRadioControlPinMode()<br/>→ setDefaultObsRxPath()"]
    L --> V["MYKONOS_getArmVersion() · :522"]
    V --> F["MYKONOS_setRfPllFrequency(RX_PLL / TX_PLL / SNIFFER_PLL) ×3 · :530-543"]
    F --> W["no_os_mdelay(200) · :549<br/>MYKONOS_checkPllsLockStatus() · :551<br/>(pllLockStatus & 0x0F) == 0x0F → PLLs locked"]
    W --> G["GPIO 配置 · :569-594<br/>setRx1/2GainCtrlPin · setTx1/2AttenCtrlPin · MYKONOS_setupGpio()"]
    G --> H["手动增益 / 衰减 · :602-653<br/>setRx1/2ManualGain(255) · setObsRxManualGain ×5<br/>setTx1/2Attenuation(10000)"]
    H --> C["MYKONOS_runInitCals(initCalMask & ~TX_LO_LEAKAGE_EXTERNAL) · :662"]
    C -.-> C1["MYKONOS_sendArmCommand(RUNINITCALS_OPCODE, payload, ...)"]
    C --> WC["MYKONOS_waitInitCals(&mykDevice, 60000, &errorFlag, &errorCode) · :668"]
    WC -.-> WC1["MYKONOS_waitArmCmdStatus()<br/>MYKONOS_getInitCalStatus()"]
    WC -.-> WC2["失败 / 超时 → MYKONOS_abortInitCals() · :676"]
    WC --> N["阶段 ④ 开始 · :719"]
```

---

## 4. 阶段 ④ 细节：JESD204B 链路启动

```mermaid
flowchart TD
    S1["4.1  MYKONOS_enableSysrefToRxFramer(1) · :719<br/>MYKONOS_enableSysrefToObsRxFramer(1) · :727<br/>MYKONOS_enableSysrefToDeframer(0) · :735<br/>MYKONOS_resetDeframer() · :741"] --> S2
    S2["4.2  adxcvr_clk_enable(tx_adxcvr) · :747<br/>axi_jesd204_tx_lane_clk_enable(tx_jesd) · :753<br/>MYKONOS_enableSysrefToDeframer(1) · :755"] --> S3
    S3["4.3  AD9528_requestSysref(1) + no_os_mdelay(1) · :766-767<br/>SYSREF → Rx / ObsRx Framer 开始发 CGS"] --> S4
    S4["4.4  adxcvr_clk_enable(rx_adxcvr) · :774<br/>axi_jesd204_rx_lane_clk_enable(rx_jesd) · :780<br/>adxcvr_clk_enable(rx_os_adxcvr) · :782<br/>axi_jesd204_rx_lane_clk_enable(rx_os_jesd) · :788"] --> S5
    S5["4.5  AD9528_requestSysref(1) + no_os_mdelay(1) · :791-792<br/>AD9528_requestSysref(1) + no_os_mdelay(5) · :793-794<br/>ILAS 阶段"] --> S6
    S6["4.6  MYKONOS_readRxFramerStatus() → 期望 0x3E · :800<br/>MYKONOS_readOrxFramerStatus() → 期望 0x3E · :807<br/>MYKONOS_readDeframerStatus() → 期望 0x28 · :818"] --> S7
    S7["4.7  MYKONOS_enableTrackingCals(trackingCalMask) · :829<br/>MYKONOS_radioOn() · :840<br/>MYKONOS_setObsRxPathSource(OBS_RXOFF) · :846<br/>MYKONOS_setObsRxPathSource(OBS_INTERNALCALS) · :851"]
    S7 -.-> RON["MYKONOS_radioOn() 内部：<br/>MYKONOS_sendArmCommand(RADIOON_OPCODE)<br/>→ MYKONOS_waitArmCmdStatus()"]
    S7 --> S8["4.8  axi_jesd204_rx_watchdog(rx_jesd / rx_os_jesd) · :857-858<br/>no_os_mdelay(1000) · :860<br/>axi_jesd204_rx_status_read + laneinfo_read · :863-865<br/>axi_jesd204_tx_status_read(tx_jesd) · :866<br/>axi_jesd204_rx_status_read(rx_os_jesd) + laneinfo_read · :867-869"] --> S9
    S9["4.9  axi_dac_init(&tx_dac) · :872<br/>axi_adc_init(&rx_adc) · :875<br/>MYKONOS_setObsRxPathSource(OBS_RX1_SNIFFERLO) · :877<br/>axi_adc_init(&rx_obs_adc) · :883"] --> OPT
    OPT["[DMA_EXAMPLE] · :892-930<br/>axi_dac_load_custom_data · axi_dmac_init ×3<br/>axi_dmac_transfer_start · wait_completion"] --> OPT2
    OPT2["[IIO_SUPPORT] · :1036-1112<br/>axi_dmac_init ×3 · iio_axi_adc_init ×2<br/>iio_axi_dac_init · iio_app_init · iio_app_run"] --> DONE
    DONE["printf Done → return 0"]
```

---

## 5. 阶段 → 关键函数 → 源文件对照

| 阶段 | 关键调用 | 实现文件 |
|------|----------|----------|
| ① SPI / GPIO | `platform_init()`、`no_os_gpio_get()`、`no_os_spi_init()` | `src/devices/adi_hal/common.c:42` |
| SPI 公共垫片 | `CMB_SPIWriteByte / CMB_SPIReadByte / CMB_SPIWriteField / CMB_SPIReadField`、`CMB_hardReset` | `src/devices/adi_hal/common.c:129-260` |
| ② AD9528 | `AD9528_resetDevice / initDeviceDataStruct / initialize / requestSysref` | `src/devices/ad9528/ad9528.c` |
| ② clkgen / JESD IP / XCVR | `axi_clkgen_init / set_rate`、`axi_jesd204_*_init_legacy`、`adxcvr_init / clk_enable` | `drivers/axi_core/clk_axi_clkgen/`、`drivers/axi_core/jesd204/` |
| ③ AD9371 | `MYKONOS_*` 全部 API | `src/devices/mykonos/mykonos.c` |
| ③ 器件配置数据 | `clockAD9528_`、`mykDevice`（Profile / FIR / Framer / Deframer / 增益表 / 输出频率） | `profiles/tx_bw200_orx_bw200_rx_bw100/myk.c`、`myk_ad9528init.c`（CMake 实际编译） |
| ③ ARM 固件 | `firmware_Mykonos_M3_bin` | `src/firmware/Mykonos_M3.h` |
| ④ AXI 数据核 / DMA / IIO | `axi_adc_init`、`axi_dac_init`、`axi_dmac_*`、`iio_app_*` | `drivers/axi_core/`、`iio/` |

### 关键参数速记

- SPI：`NO_OS_SPI_MODE_0`，`max_speed_hz = 2 MHz`，两颗芯片共用 `spi_ad_desc`，靠 `chip_select` 切换（`AD9528` / `AD9371` 各自的 `spiSettings->chipSelectIndex - 1`）。
- AD9528：VCXO 122.88 MHz → 输出 122.88 MHz 器件时钟；SYSREF 为 **NSHOT / ONE_PULSE** 模式，由 `AD9528_requestSysref()` 通过 SPI 触发。
- JESD204B 参数（`myk.c`）：Rx Framer M=4、L 由 `serializerLanesEnabled=0x03` 决定、K=32、scramble=1；ObsRx Framer M=2、lanes=0x0C；Deframer M=4、lanes=0x0F、K=32。
- 链路状态期望值：`RxFramerStatus = 0x3E`、`OrxFramerStatus = 0x3E`、`DeframerStatus = 0x28`；MCS 成功条件 `(mcsStatus & 0x0B) == 0x0B`；PLL 锁定条件 `(pllLockStatus & 0x0F) == 0x0F`。
- 失败回退顺序与初始化顺序严格相反（`error_11` → `error_1`）。
