# Hatch Grow Scale

寶寶亂動也量得準：Hatch Baby Grow 的體重，顯示在尿布台旁的觸控螢幕上，也送進 Home Assistant。

[English](README.md) · **繁體中文**

把 **Hatch Baby Grow** 智慧尿布台＋體重秤量到的**寶寶體重**送進 Home Assistant。
有兩條獨立的路可以走，另外還有一個獨立的觸控螢幕，以及一個藍牙「虛擬秤」轉接。

> ⚠️ **本專案是逆向工程的成果。** 對象是 **Hatch Baby Grow** 智慧尿布台（型號 HBG1600）。
> 舊的雲端 API 到 2026 年 11 月仍可使用。和 Hatch 的 **Rest / Restore** 整合無關（那是另一套雲端）。
> 與 Hatch Baby, Inc. 沒有任何關係。

## 螢幕

下面每張圖都是**無頭模擬器用韌體本身的介面程式**（`firmware/src/ui8.c`）畫出來的，
而且每次 commit 都會和存檔的基準圖逐像素比對。所以這就是面板上實際的樣子，不是示意圖。
介面語言可以在「設定 → 一般」切換英文或繁體中文。完整說明（英文）：
[`docs/ESP_APP_UI.md`](docs/ESP_APP_UI.md)。

| | |
|---|---|
| ![磅秤分頁](docs/img/zh/scale.png)<br>**磅秤** — 大數字就是按**記錄**會存下的值（可容忍寶寶亂動的估計值）。記錄鈕在右側，正好是拇指的位置；扣重項目在下方。「設定」裡可以改成另一種「清單」配置 | ![紀錄分頁](docs/img/zh/log.png)<br>**紀錄** — 餵奶、尿布、睡眠、擠奶、備註，點一下就直接送到 HA |
| ![成長 · 即時](docs/img/zh/growth.png)<br>**成長 · 即時** — 尿布台上過去 20 小時，每半小時一格 | ![成長 · 每月](docs/img/zh/growth-months.png)<br>**成長 · 每月** — 來自成長紀錄：每天一筆，保存 400 天 |
| ![體重分頁](docs/img/zh/weights.png)<br>**體重** — 秤重紀錄依日期分組，開機時會和 HA 對帳 | ![今日分頁](docs/img/zh/today.png)<br>**今日** — 今天的次數，以及正在計時的睡眠 |
| ![扣重分頁](docs/img/zh/tare.png)<br>**扣重** — 預先存好尿布、衣服、包巾、手套的重量 | ![設定分頁](docs/img/zh/more.png)<br>**設定** — Wi-Fi、體重秤、MQTT 伺服器、寶寶資料，全部在機器上設定 |
| ![讀數異常](docs/img/zh/rec-confirm.png)<br>**讀數異常** — 不合理的體重會先問過你才存 | ![注音鍵盤](docs/img/zh/rename-zhuyin.png)<br>**改名** — 內建注音鍵盤，見[下方說明](#注音鍵盤) |

有**兩條路**，可以擇一，也可以兩個都用：

| | A. 雲端整合 | B. ESP32 藍牙橋接 |
|---|---|---|
| 資料從哪裡來 | `data.hatchbaby.com`（要等手機 App 同步過） | **直接用藍牙**讀體重秤（不需要 App） |
| 程式位置 | `custom_components/hatch_grow/` | `firmware/`（JC3248W535 ESP32‑S3） |
| HA 實體 | `sensor.<baby>_weight` | `sensor.hatch_grow_scale_ble_weight`，加上「歸零」「記錄」按鈕 |
| 其他功能 | 歷史紀錄、百分位 | 3.5 吋觸控螢幕、扣重、成長紀錄、記錄同步上雲、虛擬秤轉接 |

---

## A. 雲端整合（`custom_components/hatch_grow`）

登入你的 Hatch Grow 帳號，每 30 分鐘抓一次，產生 **`sensor.<baby>_weight`**
（單位 kg，`device_class: weight`）。API 是從 App 逆向出來的，見 [`docs/API.md`](docs/API.md)。

| | |
|---|---|
| Base URL | `https://data.hatchbaby.com` |
| 登入 | `POST /public/v1/login` → token（最外層的 `token`） |
| 認證標頭 | `X-HatchBaby-Auth: <token>` |
| 秤重紀錄 | `GET /service/app/refresh/v3/fetch/<babyId>/0` → `payload.weights[].weight`（公克） |

**安裝：** 把 `custom_components/hatch_grow/` 複製到 HA 的 `config/custom_components/`
（或透過 HACS 加入），重新啟動，然後到**設定 → 裝置與服務 → 新增整合 → 「Hatch Grow」**，
輸入 App 的 email 和密碼。

**測試 API**（帳密只從環境變數讀，絕不 commit）：
```bash
HATCH_EMAIL=you@example.com HATCH_PASSWORD='secret' python3 tools/hatch_probe.py --raw
```

*注意：* 尿布台是用**藍牙**和手機溝通，由 App 上傳到雲端。所以這條路只有在 App 同步過之後
才看得到新的秤重紀錄。想完全不靠 App，請用 **B**。

---

## B. ESP32 藍牙橋接＋觸控螢幕（`firmware/`）

一片 **Guition JC3248W535**（ESP32‑S3，3.5 吋 320×480 AXS15231B QSPI 觸控螢幕），
**直接用藍牙**和體重秤溝通，不需要手機 App。螢幕仿照原廠 App 的樣子顯示即時體重，
並透過 MQTT 發布到 HA。

**藍牙協定**（已完整逆向，見 [`docs/BLE_PROTOCOL.md`](docs/BLE_PROTOCOL.md)）：
體重秤送出的是 24 位元的荷重元原始 ADC 值，歸零和校正由接收端自己做。不需要配對。
```
weight_g = (adc − tare) × 0.00855      # Hatch 標準斜率；每台可做兩點校正
```

**韌體做了什麼**
- 連上體重秤，空台時自動歸零，算出穩定的體重（±1 g）。
- **秤得了不肯躺好的寶寶。** 寶寶在動的時候，荷重元讀到的是 `W + (W/g)·a(t)`，
  永遠不會「穩定」下來，所以韌體不等它穩定，而是把晃動平均掉（依晃動程度調整視窗長度的
  加權平均，遇到真正的重量變化就切斷），並且自己估算誤差範圍。寶寶扭來扭去時誤差 ±3 g，
  踢腿踢到一半也只有 ±17 g；直接取一個瞬間值的話，誤差大約 1 kg。
  接著再用出生體重和日齡算出的**合理範圍**，擋掉寶寶*不可能*的重量（手壓在台上、抱起一半），
  而且會跟著寶寶長大調整，幾個月後依然準確。見 [`docs/DYNAMIC_WEIGHING.md`](docs/DYNAMIC_WEIGHING.md)。
- **不合理的體重會先問過你才存**，而不是先存下來、再跳一個你還沒看到就消失的提示。
- **七個分頁的觸控介面**，英文或繁體中文（磅秤／紀錄／成長／體重／今日／扣重／設定），
  外觀仿照 Hatch App。見 [`docs/ESP_APP_UI.md`](docs/ESP_APP_UI.md)。
- **在機器上設定**，不用開發工具：Wi-Fi 選單、藍牙體重秤選單、MQTT 伺服器（支援 mDNS 自動尋找）、
  出生體重與日期，全都是螢幕上的設定頁，存在 NVS 裡。
- **成長紀錄**：每天一筆體重，保存 400 天，獨立存放在 NVS。所以「每月」圖表不會因為
  只有 40 筆的秤重紀錄被洗掉而消失。`tools/hatch_backfill.py` 可以從 Hatch 雲端補上
  裝機以前的日子。
- **扣重項目**：預先存好尿布、衣服、包巾、手套的重量，秤重時扣掉，穿著衣服的寶寶也能記下裸重。
  **名稱可以在機器上修改**，有 ABC 和[注音鍵盤](#注音鍵盤)。
- **Wi-Fi + MQTT 自動探索**：HA 會出現一個 *Hatch Grow Scale (BLE)* 裝置，包含
  `Weight`、`Settled weight`（可容忍晃動的估計值和品質屬性）、`Last recorded`、`Stable`、
  秤重紀錄、各項活動的時間戳記，以及**歸零**和**記錄體重**按鈕。
- **記錄**：發布到 HA，**同時** POST 一筆秤重紀錄到 Hatch 雲端（`weight/v2/create`）。
- **虛擬秤轉接（概念驗證）：** 藍牙雙角色。複製體重秤的 GATT，讓**手機 App 和 ESP 可以同時使用**
  （ESP 是唯一真正連著體重秤的裝置，再轉給 App）。

**編譯／燒錄（第一次，用 USB）：**
```bash
cd firmware && ~/.platformio/penv/bin/pio run -e esp-appv8 -t upload
```
密碼類設定（Wi-Fi、MQTT、Hatch 帳密、OTA 密碼）放在**不進版控**的
`firmware/include/secrets.h`：複製 `secrets.h.example` 再填好。OTA 時電腦端也需要同一個
OTA 密碼，`platformio.ini` 從環境變數讀，不在檔案裡另存一份：

```bash
export HATCH_OTA_PASS='<和 secrets.h 裡 OTA_PASSWORD 相同的值>'
```

### 遠端開發（透過 Wi-Fi OTA，不用接線）

第一次用 USB 燒好之後，就再也不需要資料線，只要供電和 Wi-Fi。

| 功能 | 方法 |
|---|---|
| **透過 Wi-Fi 燒錄** | `tools/remote-flash.sh [esp-host] [env]`（預設 `hatch-grow.local`、`esp-appv8-ota`） |
| **即時 log 和指令** | `nc <esp-ip> 2323`，然後輸入例如 `reboot`、`wlogshow`、`calshow` |

`remote-flash.sh` 用 `espota` 把映像檔推上去。不需要先切到什麼燒錄模式：
`ArduinoOTA.onStart()` 會讓藍牙安靜下來（放開體重秤的連線、停止廣播），
並且在傳輸期間讓螢幕和 Wi-Fi 保持開著，一切自動完成。

> **為什麼要讓藍牙安靜。** Wi-Fi 和藍牙共用同一個無線電。省電模式（modem sleep）必須**開著**，
> 藍牙運作時關掉它會讓共存初始化失敗，所以傳輸要和藍牙流量、以及無線電在 beacon 之間的休眠搶時間。

> **訊號差的時候還是會失敗，而且每次失敗都要重開機。** 傳輸卡住時 `ArduinoOTA` 會逾時結束，
> 錯誤處理會重新啟動板子；而 `espota` 是以 1024 位元組為單位、一問一答地傳完整個 2.7 MB，
> 大約 2,600 次來回，每一次都得成功。實測一片掉包率 23%、延遲會突然飆到好幾秒的面板，
> 怎麼重試都過不了 34%；訊號正常時大約一分鐘就好。燒錄前先檢查連線品質，
> 不要一直重試：每次失敗都會讓一台可能正在使用的機器重開，而重開機會以當時台上的東西重新歸零。
> 見 [`docs/POWER_AND_STABILITY.md`](docs/POWER_AND_STABILITY.md)。

---

## 注音鍵盤

![用注音鍵盤改名](docs/img/zh/rename-zhuyin.png)

在「扣重」分頁點一下名稱（或從「設定 → 一般 → 扣重項目名稱」進入），就會出現改名畫面，
有兩種鍵盤：**ABC**，以及輸入中文名稱用的**注音**。改好的名稱會用在扣重分頁、
磅秤分頁的按鈕，以及所有提到這個項目的提示訊息，不論介面是哪種語言。
**清空**欄位就會恢復原本內建、會跟著語言翻譯的名稱，存下來的也是「空白」，
所以在中文介面下改過名的機器，切回英文後不會冒出中文。

### 鍵盤配置：大千

注音鍵盤用的是**大千配置**，也就是台灣每支手機上的那一種：`ㄆ` 在 `q`、`ㄇ` 在 `a`、`ㄈ` 在 `z`，
而不是ㄅㄆㄇㄈ的背誦順序。

- **第 2 到 4 排**和手機一模一樣，37 個符號裡有 30 個就在手指已經記得的位置。
- **第 1 排**是手機那一排**拿掉四個聲調鍵**。這個輸入法**不分聲調**，`ˇ ˋ ˊ ˙` 放在鍵盤最好按的位置
  只會是四個沒用的鍵。剩下七個符號依手機的順序靠左排，`ㄦ`（手機上畫在 `ㄢ` 的角落）自己佔一格。
- 確定／ABC／退格三個鍵一起放在右邊、加了底色，**退格在最角落**，和手機以及 ABC 鍵盤的位置一樣。
  ABC 刻意放在中間：手指從退格滑開時，只會切換鍵盤，不會把打到一半的名稱送出。

### 是真正的輸入法，不是一張預設名稱清單

| | |
|---|---|
| 字 | **Big5 常用國字 5401 字** |
| 詞 | **47,872 個雙音節詞**，排在單字前面：打 `ㄋㄧㄠㄅㄨ` 第一個就是**尿布** |
| 打不出的詞 | 任何一個音都可以逐字選，所以字典沒收的詞（例如安撫巾）一樣打得出來 |
| 佔用快閃記憶體 | 約 780 KB：16 px 字型 440 KB，字典表格 322 KB |

打字時，候選字會出現在輸入框下方，點一下就填入：

![注音候選字](docs/img/rename-zhuyin.png)

### 字典和字型

字典由 [`tools/gen_zhuyin.py`](tools/gen_zhuyin.py) 從 libchewing（新酷音）的讀音和詞頻產生
（授權 LGPL-2.1-or-later，產生出來的標頭檔附有授權聲明）。**字型也是從同一份字集產生的**：
如果鍵盤打得出某個字、字型卻畫不出來，寶寶的衣物清單裡就會出現一個空白方塊，
所以 `tools/gen_cjk_font.sh` 是去問字典產生器需要哪些字，而不是自己另外維護一份清單。

為什麼收整套常用字，而不是依語料頻率取前 N 個字：只取前 3000 個字的話，打不出**包巾**和**襪子**。
在一般語料裡「巾」和「襪」都很少見，而這個鍵盤要命名的四樣東西裡，就有兩樣需要它們。

---

## 硬體與材料清單

| 零件 | 數量 | 說明 |
|---|---|---|
| **Hatch Baby Grow** 智慧尿布台＋體重秤（HBG1600） | 1 | 體重秤本身，不需改裝，韌體直接用藍牙讀荷重元 |
| **Guition JC3248W535** 3.5 吋螢幕板 | 1 | ESP32-S3（16 MB 快閃記憶體、8 MB PSRAM）、320×480 觸控螢幕；唯一要買的電子零件 |
| USB-C 線 | 1 | 第一次燒錄要能傳資料；之後只供電，更新都走 Wi-Fi |
| 5 V USB 電源 | 1 | 板子一直接 USB 電源 |
| 3D 列印支架 [`display-stand.stl`](hardware/enclosure/display-stand.stl) | 1 | 讓螢幕以 45° 斜放，不需要螺絲 |

STL 已經擺好列印方向，尺寸、用料和列印注意事項（英文）見
[`hardware/README.md`](hardware/README.md)。

![支架的正面與背面](hardware/enclosure/enclosure.png)

## 進度

- [x] 雲端整合：認證、抓資料、`sensor.<baby>_weight`（kg）。
- [x] ESP32：藍牙讀值、兩點校正、仿 App 的橫向**觸控**介面。
- [x] 可容忍晃動的秤重＋合理範圍；不合理的體重先詢問。
- [x] Wi-Fi + MQTT → HA（體重、秤重紀錄、活動、歸零／記錄按鈕）；記錄同步到 Hatch 雲端。
- [x] 在機器上設定（Wi-Fi／體重秤／MQTT 伺服器／寶寶），第一次 USB 燒錄後不再需要開發工具。
- [x] 成長紀錄（每天一筆，400 天）＋從雲端補資料。
- [x] 遠端 OTA＋TCP log／指令（不用接線）；無頭介面模擬器＋基準圖測試。
- [x] 繁體中文介面與注音輸入。
- [~] 虛擬秤藍牙轉接：可以連線、會複製體重秤的識別資訊；手機 App 端到端還在進行。
- [ ] 百分位感測器；HACS 發布。

## 授權

[MIT](LICENSE)。逆向工程僅為個人互通用途。與 Hatch Baby, Inc. 沒有任何關係。
