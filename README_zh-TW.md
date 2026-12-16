# RetroX68K EMU

這是**模擬器**（neetandev/neetan fork 套皮 UI），不是 recomp；RetroDOS 才是 recomp。感謝 neetandev。本程式不含 ROM 或遊戲，全部自備。

## 放檔案

- 遊戲：`GAME\<代號>\`（軟碟 `.dim/.xdf/.hdm/.d88` 或 `.hdf` 硬碟映像）
- BIOS：`engines\roms\x68k\`（IPL + CGROM）
- MT-32 ROM：`engines\roms\mt32\`
- 標題／封面：`Info\<代號>.ini` / `Info\<代號>.jpg`（可選）

## 操作

- 選單：↑↓ 選擇、Enter 啟動、F1 說明、F2 設定、F3 語言、F5 重新掃描、Esc 離開
- 遊戲中：手把方向 + A/B（鍵盤方向鍵 + Z/X）；Alt+Enter 全螢幕
- 換片：小窗／右邊條按「下一片」「退片」，「—」縮小；需換片時自動跳出
  （只顯示文字等按鍵的提示偵測不到，請點工作列叫回小窗）
- 開機加速預設開，F2 可改
- 惡魔城音源：3 = SC-8850、2 = MT-32
- MIDI 與濾鏡在 F2 設定

## 建置

- 啟動器：`./build.sh`（或 Windows 上 `build.bat`）→ `RetroX68K.exe`
- 引擎：`build-engine.bat` → `engines\neetan.exe` + `engines\SDL3.dll`

更新只換 `RetroX68K.exe` 與 `engines\neetan.exe`；`GAME\`、`Info\`、
`RetroX68K.ini`、`saves\`、`engines\roms\` 是使用者資料，不覆蓋。
