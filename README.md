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
| **內建 USB Type-C (USB MSC)** | `PA11` (DM) / `PA12` (DP) | 停止待命時自動掛載為電腦 USB 隨身碟（`WeAct F405 ADC SD Disk`），免拔插 SD 卡即可讀檔與改設定 |
| **除錯序列埠 (USART1)** | `PA9` (TX) / `PA10` (RX) | `115200 8N1` |
| **SWD 燒錄介面** | `PA13` (SWDIO) / `PA14` (SWCLK) | J-Link SWD（400 kHz） |

## 免拔插 SD 卡使用流程（內建 USB 隨身碟模式 + 防呆保護）
1. **讀取資料與設定參數（接上電腦）**：以 USB Type-C 連接開發板與電腦，待命（LED **長亮**）時電腦會自動掛載 **`WeAct F405 ADC SD Disk`** 隨身碟，可直接開啟 `adc_XXXX.bin` 或編輯 `adc_config.txt`。
2. **連線防呆保護**：只要開發板偵測到正與電腦 USB 連線（已列舉為 USB Host / 持續收到 SOF 封包），按下 **KEY (`PC13`)** 將**禁止啟動記錄**（LED 會快閃兩下提醒並維持長亮，USB 隨身碟不斷線、不影響檔案系統）。
3. **脫機獨立採樣（拔離電腦改用行動電源 / 外部供電）**：
   - 按一下開發板 **KEY (`PC13`)** 開始採樣：LED 轉為**慢速閃爍**，開始 0 掉幀寫入新檔。
   - 再按一下 **KEY (`PC13`)** 停止採樣：寫入並安全卸載完成後，LED 恢復**長亮**。
4. **回插電腦讀檔**：將開發板接回電腦 USB，隨身碟會自動掛載並立刻看到最新產生的 `adc_XXXX.bin`，直接用 GUI 開啟即可！

## SD 卡設定檔：`adc_config.txt`

開機或每次按下開始時會讀取 SD 卡根目錄的 **`adc_config.txt`**；若檔案不存在，程式會**預設採用 `100 Hz`** 並自動建立保存該檔案。

支援的 7 段採樣速率：
- 穩定無掉幀段落：`1 Hz`、`10 Hz`、`100 Hz`、`1 kHz`、`10 kHz`、`50 kHz`
- 極限選項：**`100 kHz`**（短時間實測可達 0 掉幀；長時間錄製依 SD 卡內部整理延遲而異，偶有微量掉幀，實測約 `0.58%`）

檔案內容範例（直接填數字或帶 `Hz`/`kHz` 皆可）：
```ini
SAMPLE_RATE_HZ=10000
```

## 輸出 Binary 檔案格式：`adc_0001.bin`（依序遞增編號）

1. **Header（前 `1024 bytes` / `0x0000 ~ 0x03FF`）**：
   以 ASCII `KEY=VALUE` 描述採樣率、腳位、格式（`DATA_FORMAT=UINT16_LE`）、換算係數（`SCALE_V_PER_LSB=0.0008058608`、`VREF_V=3.300000`）、單位（`V`）、總筆數、掉幀數與時間長度，尾端以 `0x00` 補滿至精確 `1024 bytes`。
2. **Payload（從位移 `1024` / `0x0400` 開始）**：
   每筆採樣為 **3 個 16-bit Little-Endian 無號整數（`uint16`，共 6 bytes/frame，零複製直寫 SD 卡）**，依序為 `[CH1_RAW, CH2_RAW, CH3_RAW]`，透過 `V = raw × SCALE_V_PER_LSB` 換算為 **伏特 (`V`)**。GUI 與命令列工具同時向下相容舊版 V1 `FLOAT32_LE` 格式。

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

## 7 種採樣速率實機檢驗結果

- **測試日期**：2026-11-26
- **測試硬體**：WeActStudio STM32F405RGT6 CoreBoard（`168 MHz` SYSCLK、`8 MHz` HSE、`24 MHz` SDIO 4-bit DMA）+ 32 GB microSDHC（FAT32）
- **緩衝架構**：V2 `UINT16_LE`（`6 bytes/frame`）+ 兩階段 159 KB 緩衝（72 KB SRAM DMA 環 + 63 KB CCMRAM FIFO + 24 KB 獨立 SD TX 緩衝）+ `f_expand` 連續磁區預配 + 停止時 `f_truncate` 精確截斷

| 設定速率 | `adc_config.txt` 解析 | 採樣時間 (ms) | 實測寫入筆數 (frames) | 資料流量 | 掉幀 (`DROPPED`) | 滿溢 (`OVERFLOW`) | 預配空間 | 輸出檔案大小 (bytes) | 大小精確驗證 (`1024 + N×6`) | 結果 |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|:---:|:---:|
| **1 Hz** | 1 Hz | 5,441 | 5 | 6 B/s | **0** | **0** | 1 MB | 1,054 | ✅ | **PASS** |
| **10 Hz** | 10 Hz | 3,440 | 34 | 60 B/s | **0** | **0** | 1 MB | 1,228 | ✅ | **PASS** |
| **100 Hz** | 100 Hz | 2,938 | 293 | 600 B/s | **0** | **0** | 1 MB | 2,782 | ✅ | **PASS** |
| **1 kHz** | 1,000 Hz | 2,939 | 2,934 | 6 KB/s | **0** | **0** | 1 MB | 18,628 | ✅ | **PASS** |
| **10 kHz** | 10,000 Hz | 2,912 | 29,097 | 60 KB/s | **0** | **0** | 16 MB | 175,606 | ✅ | **PASS** |
| **50 kHz** | 50,000 Hz | 4,812 | 240,489 | 300 KB/s | **0** | **0** | 64 MB | 1,443,958 | ✅ | **PASS** |
| **100 kHz** *(極限選項)* | 100,000 Hz | 9,805 | 980,098 | 600 KB/s | **0** | **0** | 64 MB | 5,881,612 | ✅ | **PASS** |

> **100 kHz 長時間實測與極限選項說明**：
> - `1 Hz ~ 50 kHz` 皆可穩定達成 **0 掉幀**連續記錄。
> - **`100 kHz` 保留作為極限採樣選項**：在 10 秒等級短時間測試可達 `0` 掉幀；但在約 20.5 秒以上長時間連續錄製（實測 `adc_0030.bin`：`TOTAL_FRAMES = 2,046,880`、`DROPPED_FRAMES = 12,034`）仍可能因一般 microSD 卡偶發 > 270 ms 寫入延遲尖峰而出現微量掉幀，實測掉幀比例為 **`0.584%`**（`12,034 / (2,046,880 + 12,034)`，資料完整度 **`99.416%`**）。
> - 若量測應用要求長時間**嚴格 0 掉幀**，建議選用 **`50 kHz`（含）以下**段落，或搭配寫入延遲更低的 **U3 / V30 / 工業級 microSD 卡**。
> - 全部 7 段速率之錯誤碼皆為 `0x0`，且停止採樣後皆能透過 `f_truncate()` 精確截斷至 `1024 + TOTAL_FRAMES × 6` bytes。

## 授權條款 (License)
本專案程式碼採用 **GNU General Public License v3.0 (GPL-3.0)** 授權，詳見 [LICENSE](./LICENSE)。

專案中所引用之第三方驅動與中介層維持其原始授權條款（皆與 GPL-3.0 相容）：
- `Drivers/CMSIS`：Apache-2.0
- `Drivers/STM32F4xx_HAL_Driver`：BSD-3-Clause
- `Middlewares/Third_Party/FatFs`：FatFs / BSD-style License
