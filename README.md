# ADIP 期末專題 · 多焦影像融合

本專案使用傳統影像處理方法，將同一場景的 **A 短焦圖**和 **B 長焦圖**合成一張全焦圖，並輸出前景與背景遮罩。提供參考全焦圖 **F** 時，網頁可以將合成結果與 F 並排比較，並顯示 PSNR 與 MS-SSIM。

## 技術應用

| 技術 | 在本專案的用途 |
| --- | --- |
| C++17、OpenCV | 讀寫影像、計算 Sobel 梯度、產生遮罩、合成全焦圖與計算評估分數 |
| 形態學閉運算、連通元件 | 沿用 HW6 的做法接合遮罩的小缺口、移除小白塊及填補小黑洞 |
| HTML、CSS、JavaScript | 選取或拖放影像、並排比較、同步放大與拖曳，也能切換查看原圖及遮罩 |
| Node.js | 接收網頁選取的影像，呼叫 C++ 執行檔，將輸出圖片及分數傳回瀏覽器 |
| CMake、MinGW-w64 | 建置融合程式與 Windows 網頁啟動器 |

## 處理流程

1. **讀圖並檢查尺寸。** A、B 要是同一場景、已對齊且尺寸相同的影像。選填的 F 也需要相同尺寸，供最後評分。
2. **比較局部清晰度。** 將 A、B 轉成灰階，沿用 HW4 的 Combined Sobel，以 3×3 核計算 x、y 方向的梯度，再將絕對值相加得到邊緣強度。先比較 7×7 鄰域的平均差值，兩張圖的強度接近時改用 31×31 鄰域判斷。
3. **整理遮罩並合成。** 前景遮罩的白色位置取 A，黑色位置取 B。用閉運算和連通元件整理遮罩，再將 A 被選取的像素貼到 B。反轉前景遮罩即可得到背景遮罩。
4. **匯出與評估。** 存出全焦圖和兩張二值遮罩。有 F 時，以彩色影像計算 PSNR，以灰階影像計算五尺度 MS-SSIM。計算 MS-SSIM 時，影像的寬、高都至少需要 161 像素。

### 範例結果

用網頁的「載入範例」選入 512 安全帽資料，再按「開始處理」，可得到 **PSNR 41.01 dB**、**MS-SSIM 0.99870**。複雜物件也能使用同一流程。以 431 鐵網為例，部分網孔會被分到前景遮罩，適合用來檢查細輪廓的處理效果。

## 目錄結構

```text
ADIP-finals/
├── main.cpp             影像融合、遮罩處理與評估程式
├── CMakeLists.txt       C++ 建置設定
├── web/
│   ├── index.html       網頁結構
│   ├── styles.css       介面樣式
│   ├── app.js           選圖、顯示結果及同步縮放
│   ├── server.js        本機服務與 C++ 執行檔的接合
│   └── launcher.cpp     Windows 網頁啟動器原始碼
├── img_final_多焦/       平滑物件與複雜物件，各 6 組 A、B、F 影像
├── output/              融合圖與前後景遮罩
│   └── web/             從網頁執行的結果，每次執行各有一個資料夾
├── build/               建置後的 C++ 融合程式與建置檔案
└── Open-Fusion-Web.exe  建置後產生的 Windows 網頁啟動器
```

`build/`、`Open-Fusion-Web.exe`、`output/web/` 和本機的題目文件 `docs/` 由 `.gitignore` 排除。從 GitHub 取得專案後，請先完成下面的建置，再雙擊啟動器。

## Windows 建置與執行

### 1. 準備環境

- **Windows x64** 與 **MinGW-w64**，讓 `g++` 和 `mingw32-make` 可從 `Path` 呼叫。
- **CMake 3.16 以上**及 **Node.js 22**。網頁服務使用 Node.js 內建模組，可以直接執行。
- **與 MinGW-w64 相容的 x64 OpenCV 建置**，需包含 `core`、`imgcodecs`、`imgproc`。這份專案使用 OpenCV 5.0.0 驗證。

將 MinGW-w64、Node.js 的執行檔目錄，以及 OpenCV 的 DLL 目錄加到 Windows 的使用者 `Path`。以下面的路徑為例，OpenCV DLL 位於 `D:\opencv\build\x64\mingw\bin`。使用者 `Path` 會讓從檔案總管啟動的程式也能找到這些工具與 DLL。

### 2. 編譯

在專案根目錄開啟 PowerShell。將第一行換成自己的 OpenCV 建置路徑，並確認 `$opencvConfig` 指向含有 `OpenCVConfig.cmake` 的資料夾。

```powershell
$opencvBuild = 'D:\opencv\build'
$opencvConfig = Join-Path $opencvBuild 'x64\mingw\lib'
cmake -S . -B build -G "MinGW Makefiles" "-DOpenCV_DIR=$opencvConfig" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

編譯完成後，根目錄會有 `Open-Fusion-Web.exe`，`build/` 裡會有 `adip-finals.exe`。

### 3. 從檔案總管開啟網頁

雙擊根目錄的 `Open-Fusion-Web.exe`。啟動器會在背景啟動本機服務，並用預設瀏覽器開啟頁面。通常使用 `http://127.0.0.1:8080/`，該連接埠被占用時會改試 8081 到 8083。再次雙擊會沿用已啟動的服務。

在網頁選取 A、B 和選填的 F，或按「載入範例」，再按「開始處理」。每次執行會將全焦圖和兩張遮罩存入 `output/web/<識別碼>/`，全焦圖也可直接從頁面下載。

### 命令列用法

在專案根目錄執行 `node web/server.js`，也可以手動啟動網頁服務，並於瀏覽器開啟 [本機網頁](http://127.0.0.1:8080/)。以下指令則直接執行 C++ 融合程式。

```powershell
# 跑 img_final_多焦/ 下的全部資料
.\build\adip-finals.exe

# 跑自己指定的資料夾，檔案以 *_A、*_B 和選填的 *_F 配對
.\build\adip-finals.exe --batch "img_final_多焦\平滑物件"

# 指定一組 A、B、F
.\build\adip-finals.exe "img_final_多焦\平滑物件\512\512_A.png" "img_final_多焦\平滑物件\512\512_B.png" "img_final_多焦\平滑物件\512\512_F.png"
```

命令列會將 `*_fused.png`、`*_foreground_mask.png`、`*_background_mask.png` 存到 `output/`。批次模式會沿用輸入的子目錄結構。有 F 的組別會在命令列印出評分。

## 參考資料

- [OpenCV 文件 · Sobel Derivatives](https://docs.opencv.org/4.x/d2/d2c/tutorial_sobel_derivatives.html)
- [Wang、Simoncelli、Bovik，Multi-scale Structural Similarity for Image Quality Assessment，2003](https://eceweb.uwaterloo.ca/~z70wang/publications/msssim.html)
