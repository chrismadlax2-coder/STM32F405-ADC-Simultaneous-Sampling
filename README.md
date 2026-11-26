# WeActStudio STM32F405RGT6 CoreBoard - 3 通道同步 ADC SD 卡記錄器

適用於 [WeActStudio STM32F4 64Pin CoreBoard (STM32F405RGT6)](https://github.com/WeActStudio/WeActStudio.STM32F4_64Pin_CoreBoard) 的 3 通道真同步 ADC 採樣系統（`TIM2` 精準觸發 + `ADC1/2/3` Triple Regular Simultaneous + `DMA2` 環形緩衝 + `24 MHz SDIO 4-bit DMA` + `FatFs`）。

## 硬體腳位定義

| 功能 | 腳位 | 說明 |
|---|---|---|
| **ADC CH1** | `PA0` (`ADC1_IN0`) | 類比輸入 `0 ~ 3.3 V`（不可超過 3.3V） |
| **ADC CH2** | `PA1` (`ADC2_IN1`) | 類比輸入 `0 ~ 3.3 V`（不可超過 3.3V） |
| **ADC CH3** | `PA2` (`ADC3_IN2`) | 類比輸入 `0 ~ 3.3 V`（不可超過 3.3V） |
| **User Button (KEY)** | `PC13` | 按一下「開始採樣」，再按一下「停止採樣」 |
| **內建 LED** | `PB2` | **長亮** = 停止/待命；**慢速閃爍 (600ms)** = 採樣中；**快速閃爍 (100ms)** = SD 卡錯誤 |
| **內建 SD 卡槽 (SDIO 4-bit)** | `PC8~PC12`, `PD2`, `PA8` | 支援 FAT16 / FAT32 / exFAT（24 MHz DMA） |
| **除錯序列埠 (USART1)** | `PA9` (TX) / `PA10` (RX) | `115200 8N1` |
| **SWD 燒錄介面** | `PA13` (SWDIO) / `PA14` (SWCLK) | J-Link SWD（400 kHz） |

## SD 卡設定檔：`adc_config.txt`

開機或每次按下開始時會讀取 SD 卡根目錄的 **`adc_config.txt`**；若檔案不存在，程式會**預設採用 `100 Hz`** 並自動建立保存該檔案。

支援的 7 段採樣速率：
- `100 Hz`、`1 kHz`、`10 kHz`、`50 kHz`、`100 kHz`、`500 kHz`、`1 MHz`

檔案內容範例（直接填數字或帶 `Hz`/`kHz`/`MHz` 皆可）：
```ini
SAMPLE_RATE_HZ=10000
```

## 輸出 Binary 檔案格式：`adc_0001.bin`（依序遞增編號）

1. **Header（前 `1024 bytes` / `0x0000 ~ 0x03FF`）**：
   以 ASCII `KEY=VALUE` 描述採樣率、腳位、格式、單位、總筆數、掉幀數與時間長度，尾端以 `0x00` 補滿至精確 `1024 bytes`。
2. **Payload（從位移 `1024` / `0x0400` 開始）**：
   每筆採樣為 **3 個 IEEE-754 32-bit Little-Endian 浮點數（`float32`，共 12 bytes/frame）**，依序為 `[CH1_V, CH2_V, CH3_V]`，單位為 **伏特 (`V`)**。

使用 GUI 波形檢視器開啟 `.bin` 檔（支援三通道分離/疊加、滾輪縮放、即時游標電壓、區間統計、FFT 頻譜與 CSV 匯出）：
```powershell
python tools/adc_waveform_viewer.py
```
或直接雙擊專案根目錄的 `launch_viewer.bat`。

若要以命令列快速檢視 `.bin` 檔：
```powershell
python scripts/read_adc_bin.py E:\adc_0001.bin
```

## 編譯與 J-Link 燒錄
```powershell
cmake --build --preset Debug
cmake --build build/Debug --target flash
```

## 授權條款 (License)
本專案程式碼採用 **GNU General Public License v3.0 (GPL-3.0)** 授權，詳見 [LICENSE](./LICENSE)。

專案中所引用之第三方驅動與中介層維持其原始授權條款（皆與 GPL-3.0 相容）：
- `Drivers/CMSIS`：Apache-2.0
- `Drivers/STM32F4xx_HAL_Driver`：BSD-3-Clause
- `Middlewares/Third_Party/FatFs`：FatFs / BSD-style License
