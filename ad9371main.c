/***************************************************************************//**
 * @file   main.c  (阅读版 —— 从 ad9371 工程入口 headless.c 中剥离)
 *
 * 来源：projects/ad9371/src/app/headless.c（本工程没有独立的 main.c，
 *       真正的入口是 headless.c:55 的 main()，由 CMakeLists.txt 指定为
 *       ad9371 可执行文件的唯一源文件）。
 *
 * 本文件把 main() 中与 bring-up 主线相关的调用按【原始顺序】抽出：
 *   - 去掉了冗长的结构体初始化（时钟/链路参数在 myk.c、myk_ad9528init.c 中）
 *   - 去掉了 DMA_EXAMPLE / IIO_SUPPORT 大段分支的细节（仅保留摘要）
 *   - 函数名、参数、调用次序与原文完全一致
 *   - 注释里的 ":行号" 均对应 src/app/headless.c
 *
 * 关于芯片名称：
 *   需求描述里的 “AD9009” 在本工程中并不存在（全仓库无 ad9009 引用），
 *   本工程使用的射频收发芯片是 AD9371（ADI 内部代号 Mykonos）。
 *   因此阶段 3 按 AD9371 / Mykonos 绘制。
 *
 * 四阶段主线：
 *   [1] platform_init()         SPI + GPIO 平台初始化
 *   [2] AD9528                  时钟芯片（+ FPGA 侧 clkgen / JESD204 IP / SERDES）
 *   [3] MYKONOS (AD9371)        射频芯片初始化（含 ARM 固件、RF PLL、校准）
 *   [4] JESD204B link bring-up  SYSREF 驱动链路启动 + 状态检查
 *
 * 配套文件：
 *   analysis/main_call_flow.md    Mermaid 流程图（VS Code Markdown 预览直接渲染）
 *   analysis/main_call_flow.html  自带 SVG 的静态流程图（浏览器直接打开）
 *   analysis/call_tree.svg        完整函数调用树（静态图）
 ******************************************************************************/

/* 原文包含的主要头文件（供对照）：
 *   common.h  ad9528.h  mykonos.h  Mykonos_M3.h  mykonos_gpio.h
 *   parameters.h  app_config.h
 *   xil_cache.h  clk_axi_clkgen.h  axi_adxcvr.h
 *   axi_jesd204_rx.h  axi_jesd204_tx.h  axi_dac_core.h  axi_adc_core.h  axi_dmac.h
 */

/* 两个在 myk.c / myk_ad9528init.c 中定义、在 main() 开头被引用的全局配置对象：
 *   extern ad9528Device_t clockAD9528_;   // AD9528 的 SPI 设置 / PLL / 输出 / SYSREF 配置
 *   extern mykonosDevice_t mykDevice;     // AD9371 的 Profile / FIR / Framer / Deframer / 增益表配置
 *
 * 注：CMakeLists.txt 实际编译的是 profiles/tx_bw200_orx_bw200_rx_bw100/myk.c
 *     与同目录 myk_ad9528init.c，而不是 src/app/ 下的同名文件。
 */

int main(void)
{
	ADI_ERR error;
	mykonosErr_t mykError;
	mykonosGpioErr_t mykGpioErr;
	uint8_t pllLockStatus;
	uint8_t mcsStatus;
	uint8_t arm_major, arm_minor, arm_release;
	uint32_t initCalMask = TX_BB_FILTER | ADC_TUNER | TIA_3DB_CORNER | DC_OFFSET |
			       TX_ATTENUATION_DELAY | RX_GAIN_DELAY | FLASH_CAL |
			       PATH_DELAY | TX_LO_LEAKAGE_INTERNAL | TX_QEC_INIT |
			       LOOPBACK_RX_LO_DELAY | LOOPBACK_RX_RX_QEC_INIT |
			       RX_LO_DELAY | RX_QEC_INIT;
	uint32_t trackingCalMask = TRACK_ORX1_QEC | TRACK_ORX2_QEC | TRACK_RX1_QEC |
				   TRACK_RX2_QEC | TRACK_TX1_QEC | TRACK_TX2_QEC;
	uint8_t errorFlag, errorCode, framerStatus, obsFramerStatus, deframerStatus;
	uint32_t initCalsCompleted;
	int32_t status;
	uint32_t i;
	const char *errorString = NULL;

	ad9528Device_t *clockAD9528_device = &clockAD9528_;
	/* 其余局部变量：axi_clkgen / adxcvr / jesd204 / axi_adc / axi_dac / axi_dmac 的
	 * init 结构与实例指针，以及按 Profile 计算出的 lane rate（见 headless.c:120-270）。 */

	error = ADIERR_OK;
	errorFlag = 0;
	errorCode = 0;

	printf("Please wait...\n");

#ifdef XILINX_PLATFORM
	Xil_ICacheEnable();
	Xil_DCacheEnable();
#endif

	/* ======================================================================
	 * 阶段 1：SPI / GPIO 平台初始化                       headless.c:285
	 *   platform_init() 在 src/devices/adi_hal/common.c:42
	 * ====================================================================== */
	if (platform_init() != 0)
		goto error_1;
	/* platform_init() 内部做的事（common.c:42-127）：
	 *
	 *   // 1) 三个控制 GPIO：两颗芯片的硬复位脚 + AD9528 的 SYSREF 请求脚
	 *   no_os_gpio_get(&gpio_ad9371_resetb,   &gpio_ad9371_resetb_param);    // AD9371_RESET_B
	 *   no_os_gpio_get(&gpio_ad9528_resetb,   &gpio_ad9528_resetb_param);    // AD9528_RESET_B
	 *   no_os_gpio_get(&gpio_ad9528_sysref_req, &gpio_ad9528_sysref_param);  // AD9528_SYSREF_REQ
	 *   // 平台 ops：xil_gpio_ops（Xilinx）或 altera_gpio_ops（Altera）
	 *
	 *   // 2) 唯一的一条 SPI 总线（两颗芯片共用，靠片选区分）
	 *   spi_param.mode         = NO_OS_SPI_MODE_0;
	 *   spi_param.chip_select  = AD9371_CS;
	 *   spi_param.max_speed_hz = 2000000u;        // 2 MHz
	 *   spi_param.platform_ops = &xil_spi_ops;    // 或 &altera_spi_ops
	 *   no_os_spi_init(&spi_ad_desc, &spi_param);
	 *
	 * 之后所有芯片寄存器访问（AD9528 与 AD9371）都经过 HAL 垫片：
	 *   CMB_SPIWriteByte() / CMB_SPIReadByte() / CMB_SPIWriteField() / CMB_SPIReadField()
	 *       -> spi_ad_desc->chip_select = spiSettings->chipSelectIndex - 1;   // 按设备切片选
	 *       -> no_os_spi_write_and_read(spi_ad_desc, buf, 3);                 // 3 字节一帧
	 *   CMB_hardReset(chipSelectIndex) -> no_os_gpio_direction_output(RESETB, 1/0/1) + 1ms 延时
	 *   （common.c:129-260）
	 */

	/* ======================================================================
	 * 阶段 2：AD9528 时钟芯片 + FPGA 侧时钟 / JESD204 IP / SERDES
	 *                                                    headless.c:296-434
	 * ====================================================================== */

	/* 2.1 硬复位 AD9528（翻转 RESETB） */
	error = AD9528_resetDevice(clockAD9528_device);            /* :296 */
	/* -> CMB_hardReset(AD9528_CS) -> GPIO 输出 1 -> 0 -> 1，每步 1ms */
	if (error != ADIERR_OK)
		goto error_1;

	/* 2.2 按 VCXO / 参考 / 目标输出频率计算并填充 PLL1、PLL2、14 路输出、SYSREF 参数 */
	error = AD9528_initDeviceDataStruct(
			clockAD9528_device,
			clockAD9528_device->pll1Settings->vcxo_Frequency_Hz,   /* 122.88 MHz */
			clockAD9528_device->pll1Settings->refA_Frequency_Hz,   /* 30.72 MHz  */
			clockAD9528_device->outputSettings->outFrequency_Hz[1]); /* 122.88 MHz */
	if (error != ADIERR_OK)
		goto error_1;

	/* 2.3 通过 SPI 写全部寄存器，并等待 PLL1/PLL2 锁定 */
	error = AD9528_initialize(clockAD9528_device);             /* :314 */
	/* 内部（ad9528.c:304-500）：
	 *   AD9528_setSpiSettings()                  // 4-wire / MSB first / 16bit 指令
	 *   CMB_SPIWriteByte() × N                   // PLL1、PLL2、SYSREF、14 路输出的全部分频与使能
	 *   CMB_SPIWriteByte(AD9528_ADDR_IO_UPDATE, 0x01);
	 *   do { CMB_SPIReadByte(STATUS_READBACK0, &reg508); }
	 *   while ((reg508 & 0x27) != 0x27);         // PLL1 + PLL2 锁定 + REF 有效，超时 1000ms
	 */
	if (error != ADIERR_OK)
		printf("WARNING: AD9528_initialize() issues. Possible cause: REF_CLK not connected.\n");

	/* 2.4 FPGA 侧派生 JESD 链路时钟：lane_rate / 40
	 *     Xilinx 平台（zc706 / zcu102 / kcu105）走 axi_clkgen；Altera 走 a10 fpll */
	status = axi_clkgen_init(&rx_clkgen, &rx_clkgen_init);      /* :371 */
	status = axi_clkgen_init(&tx_clkgen, &tx_clkgen_init);      /* :376 */
	status = axi_clkgen_init(&rx_os_clkgen, &rx_os_clkgen_init);/* :381 */
	status = axi_clkgen_set_rate(rx_clkgen, rx_div40_rate_hz);  /* :387 */
	status = axi_clkgen_set_rate(tx_clkgen, tx_div40_rate_hz);  /* :392 */
	status = axi_clkgen_set_rate(rx_os_clkgen, rx_os_div40_rate_hz); /* :397 */
	/* 每个返回值均有 if (status != 0) { printf(...); goto error_N; }，此处略 */

	/* 2.5 初始化 3 个 JESD204 IP 核（只是写参数，链路尚未启动） */
	status = axi_jesd204_rx_init_legacy(&rx_jesd, &rx_jesd_init);          /* :405 */
	status = axi_jesd204_tx_init_legacy(&tx_jesd, &tx_jesd_init);          /* :410 */
	status = axi_jesd204_rx_init_legacy(&rx_os_jesd, &rx_os_jesd_init);    /* :415 */

	/* 2.6 初始化 3 个 SERDES 收发器（XCVR） */
	status = adxcvr_init(&rx_adxcvr, &rx_adxcvr_init);          /* :422 */
	status = adxcvr_init(&tx_adxcvr, &tx_adxcvr_init);          /* :427 */
	status = adxcvr_init(&rx_os_adxcvr, &rx_os_adxcvr_init);    /* :432 */

	/* ======================================================================
	 * 阶段 3：AD9371（Mykonos）射频芯片初始化              headless.c:443-712
	 * ====================================================================== */

	/* 3.1 硬复位 AD9371（翻转 RESETB） */
	if ((mykError = MYKONOS_resetDevice(&mykDevice)) != MYKONOS_ERR_OK) { /* :443 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}
	/* -> CMB_hardReset(AD9371_CS) -> GPIO 输出 1 -> 0 -> 1，每步 1ms */

	/* 3.2 器件初始化：校验结构/Profile、配置 SPI、数字时钟、等 CLKPLL、AGC、进入 Alert */
	if ((mykError = MYKONOS_initialize(&mykDevice)) != MYKONOS_ERR_OK) { /* :448 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}
	/* 内部（mykonos.c:601-1270），按顺序的关键子调用：
	 *   MYKONOS_verifyDeviceDataStructure()
	 *   MYKONOS_verifyProfiles()
	 *   MYKONOS_setSpiSettings()                 // 3/4-wire、MSB first、长指令字
	 *   ...大量 CMB_SPIWriteByte 写入时钟/Profile/SYNCB pad 配置...
	 *   MYKONOS_initDigitalClocks()
	 *   CMB_wait_ms(500); MYKONOS_waitForEvent(CLKPLLCP); MYKONOS_waitForEvent(CLKPLL_LOCK);
	 *   MYKONOS_setTxPfirSyncClk(); MYKONOS_setRxPfirSyncClk();
	 *   MYKONOS_setupRxAgc();     MYKONOS_setRxGainControlMode(MGC);
	 *   MYKONOS_setupObsRxAgc();  MYKONOS_setObsRxGainControlMode(MGC);
	 *   ...写 ENSM_CONFIG_7_0 = 0x05，进入 Alert 状态
	 */

	/* 3.3 读 CLKPLL 锁定状态（bit0 = CLKPLL） */
	if ((mykError = MYKONOS_checkPllsLockStatus(&mykDevice, &pllLockStatus)) !=
			MYKONOS_ERR_OK) {                          /* :457 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}

	/* 3.4 多片同步（MCS）：先使能，再让 AD9528 发 4 个 SYSREF 脉冲，最后关闭并读状态 */
	if ((mykError = MYKONOS_enableMultichipSync(&mykDevice, 1, &mcsStatus)) !=
			MYKONOS_ERR_OK) {                          /* :467 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}
	/* 至少需要 3 个 SYSREF 脉冲才能完成 MCS */
	AD9528_requestSysref(clockAD9528_device, 1); no_os_mdelay(1);  /* :475-476 */
	AD9528_requestSysref(clockAD9528_device, 1); no_os_mdelay(1);  /* :477-478 */
	AD9528_requestSysref(clockAD9528_device, 1); no_os_mdelay(1);  /* :479-480 */
	AD9528_requestSysref(clockAD9528_device, 1); no_os_mdelay(1);  /* :481-482 */
	/* AD9528_requestSysref() 内部：CMB_SPIWriteField(SYSREF_CTRL4, 1) + CMB_SPIWriteByte(IO_UPDATE, 1) */
	if ((mykError = MYKONOS_enableMultichipSync(&mykDevice, 0, &mcsStatus)) !=
			MYKONOS_ERR_OK) {                          /* :488 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}
	/* if ((mcsStatus & 0x0B) == 0x0B) printf("MCS successful\n"); else printf("MCS failed\n"); */

	/* 3.5 ARM 相关初始化（仅当 CLKPLL 已锁定） */
	if (pllLockStatus & 0x01) {
		printf("CLKPLL locked\n");

		if ((mykError = MYKONOS_initArm(&mykDevice)) != MYKONOS_ERR_OK) { /* :505 */
			errorString = getMykonosErrorMessage(mykError);
			goto error_11;
		}
		/* 内部（mykonos.c:13062-13190）：
		 *   MYKONOS_initSubRegisterTables()    // mykonos.c:1378-1560
		 *     ├─ MYKONOS_programFir() ×4        // TX1TX2 / RX1RX2 / OBSRX_B / OBSRX_A
		 *     ├─ MYKONOS_programRxGainTable() ×4 // RX / SNRX / ORX / LOOPBACK
		 *     ├─ MYKONOS_setRx1ManualGain() / setRx2ManualGain()
		 *     ├─ MYKONOS_setObsRxManualGain() ×5
		 *     ├─ MYKONOS_setupSerializers()
		 *     ├─ MYKONOS_setupJesd204bFramer()
		 *     ├─ MYKONOS_setupJesd204bObsRxFramer()
		 *     ├─ MYKONOS_setupDeserializers()
		 *     ├─ MYKONOS_setupJesd204bDeframer()   <<< JESD204B 参数在此写入芯片
		 *     └─ MYKONOS_setTx1Attenuation() / setTx2Attenuation()
		 *   MYKONOS_writeArmProfile()
		 *   MYKONOS_loadAdcProfiles()
		 */

		if ((mykError = MYKONOS_loadArmFromBinary(&mykDevice,
				&firmware_Mykonos_M3_bin[0],
				firmware_Mykonos_M3_bin_len)) != MYKONOS_ERR_OK) { /* :510 */
			errorString = getMykonosErrorMessage(mykError);
			goto error_11;
		}
		/* 内部（mykonos.c:13196-13315）：
		 *   MYKONOS_writeArmMem()            // 把 M3 固件写进 ARM 内存
		 *   MYKONOS_verifyArmChecksum()
		 *   MYKONOS_checkArmState(MYK_ARM_READY)
		 *   MYKONOS_setArmGpioPins(); MYKONOS_setRadioControlPinMode();
		 *   MYKONOS_setDefaultObsRxPath()
		 */
	} else {
		printf("CLKPLL not locked (0x%x)\n", pllLockStatus);
		goto error_11;   /* 原文此处 goto error_2 */
	}

	/* 3.6 读回 ARM 固件版本（成功才打印） */
	if ((mykError = MYKONOS_getArmVersion(&mykDevice, &arm_major, &arm_minor,
					      &arm_release, NULL)) == MYKONOS_ERR_OK) /* :522 */
		printf("AD9371 ARM version %d.%d.%d\n", arm_major, arm_minor, arm_release);

	/* 3.7 设置 3 个 RF PLL 频点，等 200ms 后检查锁定 */
	if ((mykError = MYKONOS_setRfPllFrequency(&mykDevice, RX_PLL,
			mykDevice.rx->rxPllLoFrequency_Hz)) != MYKONOS_ERR_OK) /* :530 */
		goto error_11;
	if ((mykError = MYKONOS_setRfPllFrequency(&mykDevice, TX_PLL,
			mykDevice.tx->txPllLoFrequency_Hz)) != MYKONOS_ERR_OK) /* :536 */
		goto error_11;
	if ((mykError = MYKONOS_setRfPllFrequency(&mykDevice, SNIFFER_PLL,
			mykDevice.obsRx->snifferPllLoFrequency_Hz)) != MYKONOS_ERR_OK) /* :542 */
		goto error_11;

	no_os_mdelay(200);                                            /* :549 */

	if ((mykError = MYKONOS_checkPllsLockStatus(&mykDevice, &pllLockStatus)) !=
			MYKONOS_ERR_OK) {                          /* :551 */
		errorString = getMykonosErrorMessage(mykError);
		goto error_11;
	}
	/* if ((pllLockStatus & 0x0F) == 0x0F) printf("PLLs locked\n"); else 失败 */

	/* 3.8 GPIO 引脚功能配置（增益控制 / 衰减控制 / 通用 GPIO 方向） */
	MYKONOS_setRx1GainCtrlPin(&mykDevice, 0, 0, 0, 0, 0);          /* :569 */
	MYKONOS_setRx2GainCtrlPin(&mykDevice, 0, 0, 0, 0, 0);          /* :575 */
	MYKONOS_setTx1AttenCtrlPin(&mykDevice, 0, 0, 0, 0, 0);         /* :581 */
	MYKONOS_setTx2AttenCtrlPin(&mykDevice, 0, 0, 0, 0, 0);         /* :587 */
	MYKONOS_setupGpio(&mykDevice);                                 /* :593 */

	/* 3.9 手动增益 / 衰减初值 */
	MYKONOS_setRx1ManualGain(&mykDevice, 255);                     /* :602 */
	MYKONOS_setRx2ManualGain(&mykDevice, 255);                     /* :607 */
	MYKONOS_setObsRxManualGain(&mykDevice, OBS_RX1_TXLO, 255);     /* :612 */
	MYKONOS_setObsRxManualGain(&mykDevice, OBS_RX2_TXLO, 255);     /* :618 */
	MYKONOS_setObsRxManualGain(&mykDevice, OBS_SNIFFER_A, 255);    /* :624 */
	MYKONOS_setObsRxManualGain(&mykDevice, OBS_SNIFFER_B, 255);    /* :630 */
	MYKONOS_setObsRxManualGain(&mykDevice, OBS_SNIFFER_C, 255);    /* :636 */
	MYKONOS_setTx1Attenuation(&mykDevice, 10000);                  /* :646 */
	MYKONOS_setTx2Attenuation(&mykDevice, 10000);                  /* :652 */

	/* 3.10 ARM 初始化校准（内部校准掩码，排除外部 TX LOL） */
	if ((mykError = MYKONOS_runInitCals(&mykDevice,
			(initCalMask & ~TX_LO_LEAKAGE_EXTERNAL))) != MYKONOS_ERR_OK) /* :662 */
		goto error_11;
	/* -> MYKONOS_sendArmCommand(RUNINITCALS_OPCODE, payload, sizeof(payload)) */

	if ((mykError = MYKONOS_waitInitCals(&mykDevice, 60000, &errorFlag,
					     &errorCode)) != MYKONOS_ERR_OK) /* :668 */
		goto error_11;
	/* 内部：MYKONOS_waitArmCmdStatus() 轮询 + MYKONOS_getInitCalStatus() */
	if ((errorFlag != 0) || (errorCode != 0)) {
		/* 校准失败/超时 -> 中止并打印已完成的校准 */
		MYKONOS_abortInitCals(&mykDevice, &initCalsCompleted); /* :676 */
	} else {
		printf("Calibrations completed successfully\n");
	}

	/* 3.11（可选）外部 TX LOL 校准：仅当 initCalMask 含 TX_LO_LEAKAGE_EXTERNAL 时执行，
	 *      需要 PA 已上电。本工程的 initCalMask 不含该位，实际跳过。(:692-708) */

	/* ======================================================================
	 * 阶段 4：JESD204B 链路启动（SYSREF 驱动的 link bring-up）
	 *                                                    headless.c:719-883
	 * ====================================================================== */

	/* 4.1 配置 SYSREF 路由：先允许到两个 Framer，禁止到 Deframer，并复位 Deframer */
	MYKONOS_enableSysrefToRxFramer(&mykDevice, 1);                 /* :719 */
	MYKONOS_enableSysrefToObsRxFramer(&mykDevice, 1);              /* :727 */
	MYKONOS_enableSysrefToDeframer(&mykDevice, 0);                 /* :735 */
	MYKONOS_resetDeframer(&mykDevice);                             /* :741 */
	/* 此时 Mykonos 正等待 SYSREF 以便从 RxFramer / ObsRxFramer 开始发送 CGS */

	/* 4.2 使能 TX 侧 SERDES 时钟 + TX JESD lane 时钟，再允许 SYSREF 到 Deframer */
	adxcvr_clk_enable(tx_adxcvr);                                  /* :747 (非 Altera) */
	axi_jesd204_tx_lane_clk_enable(tx_jesd);                       /* :753 */
	MYKONOS_enableSysrefToDeframer(&mykDevice, 1);                 /* :755 */

	/* 4.3 第 1 个 SYSREF：两个 Framer 开始发 CGS */
	AD9528_requestSysref(clockAD9528_device, 1);                   /* :766 */
	no_os_mdelay(1);                                               /* :767 */

	/* 4.4 使能 RX / RX_OS 侧 SERDES 时钟 + JESD lane 时钟 */
	adxcvr_clk_enable(rx_adxcvr);                                  /* :774 */
	axi_jesd204_rx_lane_clk_enable(rx_jesd);                       /* :780 */
	adxcvr_clk_enable(rx_os_adxcvr);                               /* :782 */
	axi_jesd204_rx_lane_clk_enable(rx_os_jesd);                    /* :788 */

	/* 4.5 再发 2 个 SYSREF 脉冲（ILAS 阶段） */
	AD9528_requestSysref(clockAD9528_device, 1);                   /* :791 */
	no_os_mdelay(1);                                               /* :792 */
	AD9528_requestSysref(clockAD9528_device, 1);                   /* :793 */
	no_os_mdelay(5);                                               /* :794 */

	/* 4.6 检查两端 Framer / Deframer 状态（0x3E = CGS+ILAS 完成，0x28 = ILAS 完成） */
	MYKONOS_readRxFramerStatus(&mykDevice, &framerStatus);         /* :800 */
	/* 不等于 0x3E 时打印 RxFramerStatus */
	MYKONOS_readOrxFramerStatus(&mykDevice, &obsFramerStatus);     /* :807 */
	MYKONOS_readDeframerStatus(&mykDevice, &deframerStatus);       /* :818 */

	/* 4.7 打开跟踪校准 + radioOn，并把 ObsRx 路径切到内部校准 */
	MYKONOS_enableTrackingCals(&mykDevice, trackingCalMask);       /* :829 */
	MYKONOS_radioOn(&mykDevice);                                   /* :840 */
	/* -> MYKONOS_sendArmCommand(RADIOON_OPCODE) + MYKONOS_waitArmCmdStatus() */
	MYKONOS_setObsRxPathSource(&mykDevice, OBS_RXOFF);             /* :846 */
	MYKONOS_setObsRxPathSource(&mykDevice, OBS_INTERNALCALS);      /* :851 */

	/* 4.8 链路看门狗、等待稳定、打印 JESD 状态 */
	axi_jesd204_rx_watchdog(rx_jesd);                              /* :857 */
	axi_jesd204_rx_watchdog(rx_os_jesd);                           /* :858 */
	no_os_mdelay(1000);                                            /* :860 */

	axi_jesd204_rx_status_read(rx_jesd);                           /* :863 */
	for (i = 0; i < rx_jesd->num_lanes; i++)
		axi_jesd204_rx_laneinfo_read(rx_jesd, i);              /* :865 */
	axi_jesd204_tx_status_read(tx_jesd);                           /* :866 */
	axi_jesd204_rx_status_read(rx_os_jesd);                        /* :867 */
	for (i = 0; i < rx_os_jesd->num_lanes; i++)
		axi_jesd204_rx_laneinfo_read(rx_os_jesd, i);           /* :869 */

	/* 4.9 AXI DAC / ADC 数据核初始化，ObsRx 切到 Sniffer 通路 */
	axi_dac_init(&tx_dac, &tx_dac_init);                           /* :872 */
	axi_adc_init(&rx_adc, &rx_adc_init);                           /* :875 */
	MYKONOS_setObsRxPathSource(&mykDevice, OBS_RX1_SNIFFERLO);     /* :877 */
	axi_adc_init(&rx_obs_adc, &rx_obs_adc_init);                   /* :883 */

#ifdef DMA_EXAMPLE
	/* 可选：AXI DMA 回环示例 (:892-930)，摘要：
	 *   axi_dac_load_custom_data(tx_dac, sine_lut_iq, ...)
	 *   axi_dmac_init(&tx_dmac) -> axi_dmac_transfer_start(tx_dmac, ...)
	 *   axi_dmac_init(&rx_dmac / &rx_obs_dmac) -> axi_dmac_transfer_start(rx_dmac, ...)
	 *   -> axi_dmac_transfer_wait_completion(rx_dmac, 500)
	 */
#endif

#ifdef IIO_SUPPORT
	/* 可选：IIO over UART 服务 (:946-1112)，摘要：
	 *   axi_dmac_init() ×3 (tx / rx / rx_obs)
	 *   iio_axi_adc_init() ×2 (rx / rx_obs) -> iio_axi_dac_init()
	 *   iio_app_init(&app, app_init_param) -> return iio_app_run(app);
	 */
#endif

	printf("Done\n");

	return 0;

	/* ======================================================================
	 * 错误回退路径（与 goto error_N 标签一一对应）：
	 *   error_11 -> 打印 errorString
	 *   error_10 -> adxcvr_remove(rx_os_adxcvr)
	 *   error_9  -> adxcvr_remove(tx_adxcvr)
	 *   error_8  -> adxcvr_remove(rx_adxcvr)
	 *   error_7  -> axi_jesd204_rx_remove(rx_os_jesd)
	 *   error_6  -> axi_jesd204_tx_remove(tx_jesd)
	 *   error_5  -> axi_jesd204_rx_remove(rx_jesd)
	 *   error_4  -> axi_clkgen_remove(rx_os_clkgen)   (Altera: altera_a10_fpll_remove)
	 *   error_3  -> axi_clkgen_remove(tx_clkgen)
	 *   error_2  -> axi_clkgen_remove(rx_clkgen)
	 *   error_1  -> platform_remove()                 // gpio_remove ×3 + spi_remove
	 *   error_0  -> 关 cache，return -1
	 * 即：初始化顺序  SPI/GPIO -> AD9528 -> clkgen -> JESD IP -> XCVR -> Mykonos，
	 *     回退顺序严格相反。
	 * ====================================================================== */
}
