// 從 wmain 開始讀，接著看 Run 怎麼選擇輸入，以及 ProcessPair 怎麼處理每組 A/B。
// 合成的核心在 MakeForegroundMask，它決定每個位置要從 A 還是 B 取像素。
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// 記錄一組 A、B 和選填的參考圖 F 的路徑，以及輸出位置和檔名前綴。
struct ImagePair {
    fs::path near_focus;
    fs::path far_focus;
    fs::path reference;
    fs::path output_folder;
    std::string name;
};

// 讀圖
cv::Mat ReadImage(const fs::path& path)
{
    // 用檔案串流讀取含中文路徑的檔案，再把讀到的資料交給 OpenCV 解碼。
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Cannot open " + path.u8string());
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), {});
    if (bytes.empty()) {
        throw std::runtime_error("Empty image file: " + path.u8string());
    }
    cv::Mat image = cv::imdecode(bytes, cv::IMREAD_COLOR);
    if (image.empty()) {
        throw std::runtime_error("Cannot decode " + path.u8string());
    }
    return image;
}

// 存圖。先讓 OpenCV 編碼成 PNG，再用檔案串流寫到指定路徑。
void SaveImage(const fs::path& path, const cv::Mat& image)
{
    std::vector<unsigned char> bytes;
    if (!cv::imencode(".png", image, bytes)) {
        throw std::runtime_error("Cannot encode " + path.u8string());
    }
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file) {
        throw std::runtime_error("Cannot write " + path.u8string());
    }
}

// 沿用 HW4 的 Combined Sobel，用灰階影像的亮度變化來量測邊緣強度。
cv::Mat CombinedSobel(const cv::Mat& image)
{
    // cv::Mat 是 OpenCV 用來儲存圖像與多維矩陣的核心類別
    cv::Mat gray;
    cv::Mat gx;
    cv::Mat gy;
    cv::cvtColor(image, gray, cv::COLOR_BGR2GRAY);
    // 用 3×3 Sobel 核分別計算 x、y 方向的梯度。
    cv::Sobel(gray, gx, CV_32F, 1, 0, 3, 1, 0, cv::BORDER_REPLICATE);
    cv::Sobel(gray, gy, CV_32F, 0, 1, 3, 1, 0, cv::BORDER_REPLICATE);
    // 把兩個方向的絕對值相加。值越大，這個位置的亮度變化越明顯。
    cv::Mat magnitude = cv::abs(gx) + cv::abs(gy);
    return magnitude;
}

// 找出值為 from 的小塊，將符合條件的區塊改成 to。
void ReplaceSmallComponents(cv::Mat& mask, int from, int to, int max_area,
                            bool preserve_border)
{
    cv::Mat labels;
    cv::Mat stats;
    cv::Mat centroids;
    const cv::Mat selected = mask == from;
    // 連通元件會替每個相連區塊編號。找白塊時包含斜鄰，找黑洞時只看上下左右。
    const int count = cv::connectedComponentsWithStats(selected, labels, stats, centroids,
                                                        from == 255 ? 8 : 4);
    // 編號 0 是連通元件分析的背景，從 1 開始檢查每個找到的區塊。
    for (int label = 1; label < count; ++label) {
        if (stats.at<int>(label, cv::CC_STAT_AREA) > max_area) {
            continue;
        }
        const cv::Rect bounds(stats.at<int>(label, cv::CC_STAT_LEFT),
                              stats.at<int>(label, cv::CC_STAT_TOP),
                              stats.at<int>(label, cv::CC_STAT_WIDTH),
                              stats.at<int>(label, cv::CC_STAT_HEIGHT));
        // 填洞時保留碰到影像外框的黑塊，因為它和外部背景相連。
        if (preserve_border && (bounds.x == 0 || bounds.y == 0 ||
            bounds.br().x == mask.cols || bounds.br().y == mask.rows)) {
            continue;
        }
        mask(bounds).setTo(to, labels(bounds) == label);
    }
}

// 前景遮罩。白色（255）表示取 A，黑色（0）表示取 B。
cv::Mat MakeForegroundMask(const cv::Mat& near_focus, const cv::Mat& far_focus)
{
    const cv::Mat near_sobel = CombinedSobel(near_focus);
    const cv::Mat far_sobel = CombinedSobel(far_focus);
    // 比較同一位置的 Sobel 強度。差值為正時偏向 A，為負時偏向 B。
    cv::Mat signed_difference = near_sobel - far_sobel;
    cv::Mat local_difference;
    cv::Mat local_strength;
    // 先看 7×7 鄰域的平均差值，讓周圍像素一起影響判斷。
    cv::blur(signed_difference, local_difference, cv::Size(7, 7));
    cv::blur(near_sobel + far_sobel, local_strength, cv::Size(7, 7));

    // 7×7 平均差值的絕對值低於或等於門檻時，改用 31×31 鄰域判斷。
    cv::Mat wider_difference;
    cv::blur(signed_difference, wider_difference, cv::Size(31, 31));
    // 依兩張圖的局部邊緣強度調整容許差距。常數 2 是門檻的下限。
    cv::Mat margin = local_strength * 0.10 + 2.0;
    const cv::Mat uncertain = cv::abs(local_difference) <= margin;
    cv::Mat foreground = local_difference > 0;
    const cv::Mat wider_foreground = wider_difference > 0;
    wider_foreground.copyTo(foreground, uncertain);

    // 沿用 HW6 的閉運算接合小缺口，再去除小白塊、填補小黑洞。
    const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_CROSS, cv::Size(3, 3));
    cv::morphologyEx(foreground, foreground, cv::MORPH_CLOSE, kernel);
    ReplaceSmallComponents(foreground, 255, 0, 12, false);
    ReplaceSmallComponents(foreground, 0, 255, 12, true);
    return foreground;
}

// 計算 PSNR。比較合成圖與 F 的各個色彩通道，平均平方誤差越小，分數越高。
double CalculatePsnr(const cv::Mat& image, const cv::Mat& reference)
{
    const double squared_error = cv::norm(image, reference, cv::NORM_L2SQR);
    if (squared_error == 0.0) {
        return std::numeric_limits<double>::infinity();
    }
    const double mse = squared_error / (static_cast<double>(image.total()) * image.channels());
    return 10.0 * std::log10(255.0 * 255.0 / mse);
}

// 寬高各縮為一半。遇到奇數尺寸，先複製最右欄或最下列補齊。
cv::Mat DownsampleByTwo(const cv::Mat& image)
{
    cv::Mat padded;
    cv::copyMakeBorder(image, padded, 0, image.rows % 2, 0, image.cols % 2, cv::BORDER_REPLICATE);
    cv::Mat downsampled;
    cv::resize(padded, downsampled, cv::Size(padded.cols / 2, padded.rows / 2), 0, 0, cv::INTER_AREA);
    return downsampled;
}

// 計算 MS-SSIM。把圖縮成五種尺度，綜合比較合成圖與 F 的結構相似度。
std::optional<double> CalculateMsSsim(const cv::Mat& image, const cv::Mat& reference)
{
    // 縮小四次後仍需容納 11×11 的比較視窗，因此原圖短邊至少要有 161 像素。
    if (std::min(image.rows, image.cols) < 161) {
        return std::nullopt;
    }
    // 使用 Wang、Simoncelli、Bovik 於 2003 年提出的五個尺度權重。
    const std::array<double, 5> weights = {0.0448, 0.2856, 0.3001, 0.2363, 0.1333};
    constexpr double c1 = 0.01 * 0.01;
    constexpr double c2 = 0.03 * 0.03;
    cv::Mat a;
    cv::Mat b;
    cv::cvtColor(image, a, cv::COLOR_BGR2GRAY);
    cv::cvtColor(reference, b, cv::COLOR_BGR2GRAY);
    a.convertTo(a, CV_32F, 1.0 / 255.0);
    b.convertTo(b, CV_32F, 1.0 / 255.0);
    const auto gaussian = [](const cv::Mat& input) {
        cv::Mat filtered;
        cv::GaussianBlur(input, filtered, cv::Size(11, 11), 1.5);
        return filtered;
    };

    double result = 1.0;
    for (std::size_t level = 0; level < weights.size(); ++level) {
        // 算出局部平均、變異數及共變異數，再用它們衡量對比與結構是否相似。
        const cv::Mat mu_a = gaussian(a);
        const cv::Mat mu_b = gaussian(b);
        const cv::Mat var_a = gaussian(a.mul(a)) - mu_a.mul(mu_a);
        const cv::Mat var_b = gaussian(b.mul(b)) - mu_b.mul(mu_b);
        const cv::Mat covariance = gaussian(a.mul(b)) - mu_a.mul(mu_b);
        cv::Mat similarity;
        cv::divide(2.0 * covariance + c2, var_a + var_b + c2, similarity);
        // 在最小的圖上，把亮度相似度一起算進去。
        if (level + 1 == weights.size()) {
            cv::Mat luminance;
            cv::divide(2.0 * mu_a.mul(mu_b) + c1, mu_a.mul(mu_a) + mu_b.mul(mu_b) + c1, luminance);
            similarity = similarity.mul(luminance);
        }
        const cv::Rect valid(5, 5, similarity.cols - 10, similarity.rows - 10);
        result *= std::pow(std::clamp(cv::mean(similarity(valid))[0], 0.0, 1.0), weights[level]);
        if (level + 1 < weights.size()) {
            a = DownsampleByTwo(a);
            b = DownsampleByTwo(b);
        }
    }
    return result;
}

// 處理一組 A、B，並在有 F 時印出評估分數。
void ProcessPair(const ImagePair& pair)
{
    const auto started = std::chrono::steady_clock::now();

    // 1. 讀入 A、B 並檢查尺寸。有提供 F 時一併載入，供最後評分。
    const cv::Mat near_focus = ReadImage(pair.near_focus);
    const cv::Mat far_focus = ReadImage(pair.far_focus);
    if (near_focus.size() != far_focus.size()) {
        throw std::runtime_error("A and B must have the same dimensions");
    }
    cv::Mat reference;
    if (!pair.reference.empty()) {
        reference = ReadImage(pair.reference);
        if (reference.size() != near_focus.size()) {
            throw std::runtime_error("F must have the same dimensions as A and B");
        }
    }

    // 2. 產生前景遮罩。白色位置取 A，其他位置取 B。反轉黑白得到背景遮罩。
    const cv::Mat foreground = MakeForegroundMask(near_focus, far_focus);
    cv::Mat background;
    cv::bitwise_not(foreground, background);
    cv::Mat fused = far_focus.clone();
    near_focus.copyTo(fused, foreground);

    // 3. 匯出全焦圖與兩張二值遮罩。計時到存檔結束，再開始評分。
    fs::create_directories(pair.output_folder);
    SaveImage(pair.output_folder / fs::u8path(pair.name + "_fused.png"), fused);
    SaveImage(pair.output_folder / fs::u8path(pair.name + "_foreground_mask.png"), foreground);
    SaveImage(pair.output_folder / fs::u8path(pair.name + "_background_mask.png"), background);
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();

    std::cout << pair.name << ": " << std::fixed << std::setprecision(1) << elapsed << " ms";
    if (!reference.empty()) {
        const auto ms_ssim = CalculateMsSsim(fused, reference);
        std::cout << "  PSNR " << std::setprecision(2) << CalculatePsnr(fused, reference) << " dB"
                  << "  MS-SSIM ";
        if (ms_ssim) {
            std::cout << std::setprecision(5) << *ms_ssim;
        } else {
            std::cout << "n/a (minimum side length is 161 pixels)";
        }
    }
    std::cout << '\n';
    // 4. 函式結束時，區域 cv::Mat 會自動釋放它所持有的影像資源。
}

// 批次模式以 *_A 檔案為起點，組出同一資料夾裡的 B 與 F 路徑。
std::vector<ImagePair> FindPairs(const fs::path& dataset)
{
    std::vector<ImagePair> pairs;
    for (const auto& file : fs::recursive_directory_iterator(dataset)) {
        if (!file.is_regular_file()) {
            continue;
        }
        const fs::path& input = file.path();
        const std::string stem = input.stem().u8string();
        if (stem.size() < 3 || stem.compare(stem.size() - 2, 2, "_A") != 0) {
            continue;
        }
        const std::string name = stem.substr(0, stem.size() - 2);
        const std::string ext = input.extension().u8string();
        const fs::path parent = input.parent_path();
        const fs::path reference = parent / fs::u8path(name + "_F" + ext);
        // 輸出到 output，沿用輸入在資料集中的相對資料夾結構。
        pairs.push_back({input, parent / fs::u8path(name + "_B" + ext),
                         fs::is_regular_file(reference) ? reference : fs::path(),
                         fs::path("output") / parent.lexically_relative(dataset), name});
    }
    std::sort(pairs.begin(), pairs.end(), [](const ImagePair& a, const ImagePair& b) {
        return a.near_focus < b.near_focus;
    });
    return pairs;
}

void PrintUsage()
{
    std::cout << "Usage: adip-finals [--batch <dataset folder> | <A> <B> [F]]\n"
                 "Without arguments, process the bundled dataset. Output is written to output/.\n";
}

// 依指令列參數取得影像配對清單，再逐組處理。
int Run(const std::vector<fs::path>& arguments)
{
    try {
        std::vector<ImagePair> pairs;
        if (arguments.empty()) {
            pairs = FindPairs(fs::u8path(u8"img_final_多焦"));
        } else if (arguments[0] == "--batch" && arguments.size() == 2) {
            pairs = FindPairs(arguments[1].lexically_normal());
        } else if (arguments[0] == "--help" && arguments.size() == 1) {
            PrintUsage();
            return 0;
        } else if (arguments[0] != "--batch" && (arguments.size() == 2 || arguments.size() == 3)) {
            std::string name = arguments[0].stem().u8string();
            if (name.size() > 2 && name.compare(name.size() - 2, 2, "_A") == 0) {
                name.resize(name.size() - 2);
            }
            pairs.push_back({arguments[0], arguments[1],
                             arguments.size() == 3 ? arguments[2] : fs::path(), "output", name});
        } else {
            PrintUsage();
            return 2;
        }

        if (pairs.empty()) {
            throw std::runtime_error("No *_A image files found in the dataset");
        }
        std::size_t failed = 0;
        for (const auto& pair : pairs) {
            try {
                ProcessPair(pair);
            } catch (const std::exception& error) {
                ++failed;
                std::cerr << pair.name << ": " << error.what() << '\n';
            }
        }
        std::cout << "Exported " << pairs.size() - failed << '/' << pairs.size() << " image sets\n";
        return failed == 0 ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

} // namespace

#ifdef _WIN32
// Windows 用 wmain 接收指令列參數，讓指定的路徑可以包含中文。
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    return Run(std::vector<fs::path>(argv + 1, argv + argc));
}
