#include <opencv2/opencv.hpp>

#include <iostream>
#include <filesystem>
#include <vector>
#include <string>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <iomanip>

namespace fs = std::filesystem;


// ============================================================
// Unicode-safe image reader
// ============================================================
cv::Mat ImreadUnicode(
    const fs::path& path,
    int flags)
{
    std::ifstream file(path, std::ios::binary);

    if (!file) {
        return cv::Mat();
    }

    std::vector<unsigned char> buffer(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>()
    );

    if (buffer.empty()) {
        return cv::Mat();
    }

    return cv::imdecode(buffer, flags);
}


// ============================================================
// Unicode-safe image writer
// ============================================================
bool ImwriteUnicode(
    const fs::path& path,
    const cv::Mat& image)
{
    std::vector<unsigned char> buffer;

    if (!cv::imencode(".png", image, buffer)) {
        return false;
    }

    std::ofstream file(path, std::ios::binary);

    if (!file) {
        return false;
    }

    file.write(
        reinterpret_cast<const char*>(buffer.data()),
        static_cast<std::streamsize>(buffer.size())
    );

    return static_cast<bool>(file);
}


// ============================================================
// Save 0~1 float image as 0~255 grayscale PNG
// ============================================================
bool SaveFloatGrayImage(
    const fs::path& path,
    const cv::Mat& srcFloat01)
{
    cv::Mat clipped;
    cv::Mat display;

    cv::min(srcFloat01, 1.0f, clipped);
    cv::max(clipped, 0.0f, clipped);

    clipped.convertTo(
        display,
        CV_8U,
        255.0
    );

    return ImwriteUnicode(path, display);
}


// ============================================================
// Find source image by stem, independent of extension
// Example: 431_A.png / 431_A.jpg / 431_A.bmp
// ============================================================
fs::path FindImageByStem(
    const fs::path& folder,
    const std::string& stem)
{
    if (!fs::exists(folder) || !fs::is_directory(folder)) {
        return fs::path();
    }

    const std::vector<std::string> extensions = {
        ".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff"
    };

    for (const std::string& ext : extensions) {
        fs::path candidate = folder / fs::u8path(stem + ext);

        if (fs::is_regular_file(candidate)) {
            return candidate;
        }
    }

    // Fallback: scan folder and compare stems case-sensitively.
    for (const auto& entry : fs::directory_iterator(folder)) {
        if (!entry.is_regular_file()) {
            continue;
        }

        if (entry.path().stem().u8string() == stem) {
            return entry.path();
        }
    }

    return fs::path();
}


// ============================================================
// Same Combined Sobel focus measure used by Level 1 / Level 2
// ============================================================
cv::Mat CombinedSobel(
    const cv::Mat& image)
{
    cv::Mat gray;
    cv::Mat gx;
    cv::Mat gy;

    cv::cvtColor(
        image,
        gray,
        cv::COLOR_BGR2GRAY
    );

    cv::Sobel(
        gray,
        gx,
        CV_32F,
        1,
        0,
        3,
        1,
        0,
        cv::BORDER_REPLICATE
    );

    cv::Sobel(
        gray,
        gy,
        CV_32F,
        0,
        1,
        3,
        1,
        0,
        cv::BORDER_REPLICATE
    );

    return cv::abs(gx) + cv::abs(gy);
}


// ============================================================
// Build continuous focus-strength map (0~1)
//
// Important:
// - Uses the SAME Sobel focus measure as Level 1 / Level 2.
// - Uses the SAME 7x7 local window.
// - Uses the SAME 31x31 wider window in uncertain areas.
// - Output is only the MAGNITUDE of preference, not A/B direction.
//
// strength = |A - B| / (A + B + epsilon)
//
// 0.0 = A and B have almost the same focus response
// 1.0 = one image is much more focused than the other
// ============================================================
cv::Mat MakeFocusStrengthMap(
    const cv::Mat& nearFocus,
    const cv::Mat& farFocus,
    cv::Mat* effectiveSignedDifference = nullptr)
{
    const cv::Mat nearSobel =
        CombinedSobel(nearFocus);

    const cv::Mat farSobel =
        CombinedSobel(farFocus);

    const cv::Mat signedDifference =
        nearSobel - farSobel;

    const cv::Mat summedStrength =
        nearSobel + farSobel;

    cv::Mat localDifference;
    cv::Mat localStrength;

    cv::blur(
        signedDifference,
        localDifference,
        cv::Size(7, 7)
    );

    cv::blur(
        summedStrength,
        localStrength,
        cv::Size(7, 7)
    );

    cv::Mat widerDifference;
    cv::Mat widerStrength;

    cv::blur(
        signedDifference,
        widerDifference,
        cv::Size(31, 31)
    );

    cv::blur(
        summedStrength,
        widerStrength,
        cv::Size(31, 31)
    );

    // Same uncertainty rule used by MakeForegroundMask().
    const cv::Mat margin =
        localStrength * 0.10f + 2.0f;

    const cv::Mat uncertain =
        cv::abs(localDifference) <= margin;

    cv::Mat effectiveDifference =
        localDifference.clone();

    cv::Mat effectiveStrength =
        localStrength.clone();

    widerDifference.copyTo(
        effectiveDifference,
        uncertain
    );

    widerStrength.copyTo(
        effectiveStrength,
        uncertain
    );

    cv::Mat normalizedDifference;

    cv::divide(
        effectiveDifference,
        effectiveStrength + 1e-6f,
        normalizedDifference
    );

    cv::min(
        normalizedDifference,
        1.0f,
        normalizedDifference
    );

    cv::max(
        normalizedDifference,
        -1.0f,
        normalizedDifference
    );

    if (effectiveSignedDifference != nullptr) {
        *effectiveSignedDifference =
            normalizedDifference.clone();
    }

    cv::Mat focusStrength =
        cv::abs(normalizedDifference);

    // Mild nonlinear contrast expansion for weak focus differences.
    // gamma < 1 boosts low/mid confidence while preserving ordering
    // and keeping the range inside [0, 1].
    // 0.75 is intentionally conservative for this validation pass.
    cv::pow(
        focusStrength,
        0.75f,
        focusStrength
    );

    return focusStrength;
}


// ============================================================
// Build soft pseudo-depth from Level 1/2 masks + focus strength
//
// The binary masks still decide the DIRECTION:
//   foreground mask > background mask => near side
//   background mask > foreground mask => far side
//
// Focus strength decides HOW STRONGLY near/far it should be.
//
// This avoids the old hard mapping:
//   foreground -> 0.25
//   background -> 1.00
//
// Instead an uncertain pixel stays near the middle depth.
// ============================================================
cv::Mat BuildSoftPseudoDepth(
    const cv::Mat& foregroundMask,
    const cv::Mat& backgroundMask,
    const cv::Mat& focusStrength,
    const cv::Mat& signedFocusDifference,
    float foregroundDepth,
    float backgroundDepth)
{
    const float middleDepth =
        0.5f *
        (foregroundDepth + backgroundDepth);

    cv::Mat depth(
        foregroundMask.rows,
        foregroundMask.cols,
        CV_32F,
        cv::Scalar(middleDepth)
    );

    for (int y = 0; y < depth.rows; ++y) {
        for (int x = 0; x < depth.cols; ++x) {

            const unsigned char fg =
                foregroundMask.at<unsigned char>(y, x);

            const unsigned char bg =
                backgroundMask.at<unsigned char>(y, x);

            const float strength =
                std::clamp(
                    focusStrength.at<float>(y, x),
                    0.0f,
                    1.0f
                );

            float value = middleDepth;

            if (fg > bg) {
                // Foreground direction:
                // strength 0 -> middle
                // strength 1 -> foregroundDepth
                value =
                    middleDepth -
                    strength *
                    (middleDepth - foregroundDepth);
            }
            else if (bg > fg) {
                // Background direction:
                // strength 0 -> middle
                // strength 1 -> backgroundDepth
                value =
                    middleDepth +
                    strength *
                    (backgroundDepth - middleDepth);
            }
            else {
                // Safety fallback if masks are inconsistent.
                const float signedValue =
                    signedFocusDifference.at<float>(y, x);

                if (signedValue >= 0.0f) {
                    value =
                        middleDepth -
                        strength *
                        (middleDepth - foregroundDepth);
                }
                else {
                    value =
                        middleDepth +
                        strength *
                        (backgroundDepth - middleDepth);
                }
            }

            depth.at<float>(y, x) = value;
        }
    }

    return depth;
}


// ============================================================
// Virtual light source
// ============================================================
cv::Mat ApplyVirtualLight(
    const cv::Mat& input,
    float lightX,
    float lightY,
    float intensity,
    float sigma)
{
    cv::Mat result =
        input.clone();

    const int width =
        input.cols;

    const int height =
        input.rows;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {

            const float nx =
                static_cast<float>(x) /
                static_cast<float>(width);

            const float ny =
                static_cast<float>(y) /
                static_cast<float>(height);

            const float dx =
                nx - lightX;

            const float dy =
                ny - lightY;

            const float distance2 =
                dx * dx + dy * dy;

            const float light =
                std::exp(
                    -distance2 /
                    (
                        2.0f *
                        sigma *
                        sigma
                    )
                );

            cv::Vec3f& pixel =
                result.at<cv::Vec3f>(y, x);

            // OpenCV uses BGR.
            const cv::Vec3f lightColor(
                0.85f,
                0.95f,
                1.00f
            );

            for (int c = 0; c < 3; ++c) {
                pixel[c] +=
                    intensity *
                    light *
                    lightColor[c];

                pixel[c] =
                    std::min(
                        pixel[c],
                        1.0f
                    );
            }
        }
    }

    return result;
}


// ============================================================
// Foreground ratio helper
// ============================================================
double GetForegroundRatio(
    const cv::Mat& mask)
{
    const int foregroundPixels =
        cv::countNonZero(mask);

    const int totalPixels =
        mask.rows * mask.cols;

    if (totalPixels <= 0) {
        return 0.0;
    }

    return
        100.0 *
        static_cast<double>(foregroundPixels) /
        static_cast<double>(totalPixels);
}


// ============================================================
// Process one dataset case
// ============================================================
bool ProcessCase(
    const std::string& caseName,
    const fs::path& categoryFolder)
{
    std::cout
        << "\n========================================\n"
        << "Processing case: "
        << caseName
        << "\n"
        << "========================================\n";


    // ========================================================
    // 1. Paths
    // ========================================================
    const fs::path resultInputDir =
        fs::path("output") /
        categoryFolder /
        caseName;

    const fs::path sourceInputDir =
        fs::u8path(u8"img_final_多焦") /
        categoryFolder /
        caseName;

    // IMPORTANT:
    // Use a NEW folder so the old Level 3 outputs are preserved.
    const fs::path outputDir =
        fs::path("report_assets") /
        "Level3_soft_test_v3" /
        caseName;

    fs::create_directories(outputDir);


    const fs::path fusedPath =
        resultInputDir /
        (caseName + "_fused.png");

    const fs::path fgMaskPath =
        resultInputDir /
        (caseName + "_foreground_mask.png");

    const fs::path bgMaskPath =
        resultInputDir /
        (caseName + "_background_mask.png");

    const fs::path nearFocusPath =
        FindImageByStem(
            sourceInputDir,
            caseName + "_A"
        );

    const fs::path farFocusPath =
        FindImageByStem(
            sourceInputDir,
            caseName + "_B"
        );


    // ========================================================
    // 2. Read images
    // ========================================================
    cv::Mat fused =
        ImreadUnicode(
            fusedPath,
            cv::IMREAD_COLOR
        );

    cv::Mat fgMask =
        ImreadUnicode(
            fgMaskPath,
            cv::IMREAD_GRAYSCALE
        );

    cv::Mat bgMask =
        ImreadUnicode(
            bgMaskPath,
            cv::IMREAD_GRAYSCALE
        );

    cv::Mat nearFocus =
        ImreadUnicode(
            nearFocusPath,
            cv::IMREAD_COLOR
        );

    cv::Mat farFocus =
        ImreadUnicode(
            farFocusPath,
            cv::IMREAD_COLOR
        );


    if (fused.empty()) {
        std::cerr
            << "Cannot read fused image for case "
            << caseName
            << "\n";
        return false;
    }

    if (fgMask.empty()) {
        std::cerr
            << "Cannot read foreground mask for case "
            << caseName
            << "\n";
        return false;
    }

    if (bgMask.empty()) {
        std::cerr
            << "Cannot read background mask for case "
            << caseName
            << "\n";
        return false;
    }

    if (nearFocus.empty()) {
        std::cerr
            << "Cannot read source A image for case "
            << caseName
            << " from "
            << sourceInputDir.string()
            << "\n";
        return false;
    }

    if (farFocus.empty()) {
        std::cerr
            << "Cannot read source B image for case "
            << caseName
            << " from "
            << sourceInputDir.string()
            << "\n";
        return false;
    }


    if (
        fused.size() != fgMask.size() ||
        fused.size() != bgMask.size() ||
        fused.size() != nearFocus.size() ||
        fused.size() != farFocus.size()
    ) {
        std::cerr
            << "Image size mismatch for case "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 3. Parameters
    // Keep the existing Level 3 atmospheric parameters.
    // ========================================================
    const float foregroundDepth =
        0.25f;

    const float backgroundDepth =
        1.00f;

    const float beta =
        0.80f;

    const cv::Vec3f A(
        0.92f,
        0.92f,
        0.92f
    );

    const float lightIntensity =
        0.15f;

    const float lightSigma =
        0.28f;


    // ========================================================
    // 4. Binary masks are inherited from Level 1 / Level 2.
    // They decide near/far DIRECTION only.
    // ========================================================
    cv::threshold(
        fgMask,
        fgMask,
        127,
        255,
        cv::THRESH_BINARY
    );

    cv::threshold(
        bgMask,
        bgMask,
        127,
        255,
        cv::THRESH_BINARY
    );


    // ========================================================
    // 5. Build continuous focus strength using the same
    // focus-measure logic as Level 1 / Level 2.
    // ========================================================
    cv::Mat signedFocusDifference;

    cv::Mat focusStrength =
        MakeFocusStrengthMap(
            nearFocus,
            farFocus,
            &signedFocusDifference
        );


    const fs::path focusStrengthPath =
        outputDir /
        (caseName + "_focus_strength.png");

    if (!SaveFloatGrayImage(
            focusStrengthPath,
            focusStrength))
    {
        std::cerr
            << "Cannot save focus strength for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 6. Soft pseudo-depth
    //
    // Old method:
    // foreground => 0.25
    // background => 1.00
    //
    // New method:
    // binary mask = direction
    // focus strength = distance from middle depth
    // ========================================================
    cv::Mat depth =
        BuildSoftPseudoDepth(
            fgMask,
            bgMask,
            focusStrength,
            signedFocusDifference,
            foregroundDepth,
            backgroundDepth
        );


    // Soft depth is already continuous, so use a smaller 15x15 Gaussian
    // to preserve useful depth variation while still suppressing noise.
    cv::GaussianBlur(
        depth,
        depth,
        cv::Size(15, 15),
        0
    );


    const fs::path depthPath =
        outputDir /
        (caseName + "_soft_depth.png");

    if (!SaveFloatGrayImage(
            depthPath,
            depth))
    {
        std::cerr
            << "Cannot save soft depth for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 7. Transmission map
    // t(x) = exp(-beta * d(x))
    // ========================================================
    cv::Mat transmission;

    cv::exp(
        -beta * depth,
        transmission
    );


    const fs::path transmissionPath =
        outputDir /
        (caseName + "_transmission.png");

    if (!SaveFloatGrayImage(
            transmissionPath,
            transmission))
    {
        std::cerr
            << "Cannot save transmission map for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 8. Atmospheric scattering
    // I(x) = J(x)t(x) + A(1-t(x))
    // ========================================================
    cv::Mat fusedFloat;

    fused.convertTo(
        fusedFloat,
        CV_32FC3,
        1.0 / 255.0
    );


    std::vector<cv::Mat> channels(3);

    cv::split(
        fusedFloat,
        channels
    );


    cv::Mat oneMinusT =
        1.0f - transmission;


    for (int c = 0; c < 3; ++c) {
        channels[c] =
            channels[c].mul(transmission)
            +
            A[c] * oneMinusT;
    }


    cv::Mat level3Float;
    cv::Mat level3Result;

    cv::merge(
        channels,
        level3Float
    );

    level3Float.convertTo(
        level3Result,
        CV_8UC3,
        255.0
    );


    const fs::path resultPath =
        outputDir /
        (caseName + "_level3_result.png");

    if (!ImwriteUnicode(
            resultPath,
            level3Result))
    {
        std::cerr
            << "Cannot save Level 3 result for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 9. Left virtual light
    // ========================================================
    cv::Mat lightLeftFloat =
        ApplyVirtualLight(
            level3Float,
            0.20f,
            0.20f,
            lightIntensity,
            lightSigma
        );

    cv::Mat lightLeftResult;

    lightLeftFloat.convertTo(
        lightLeftResult,
        CV_8UC3,
        255.0
    );

    const fs::path lightLeftPath =
        outputDir /
        (caseName + "_light_left.png");

    if (!ImwriteUnicode(
            lightLeftPath,
            lightLeftResult))
    {
        std::cerr
            << "Cannot save left-light result for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 10. Right virtual light
    // ========================================================
    cv::Mat lightRightFloat =
        ApplyVirtualLight(
            level3Float,
            0.80f,
            0.20f,
            lightIntensity,
            lightSigma
        );

    cv::Mat lightRightResult;

    lightRightFloat.convertTo(
        lightRightResult,
        CV_8UC3,
        255.0
    );

    const fs::path lightRightPath =
        outputDir /
        (caseName + "_light_right.png");

    if (!ImwriteUnicode(
            lightRightPath,
            lightRightResult))
    {
        std::cerr
            << "Cannot save right-light result for "
            << caseName
            << "\n";
        return false;
    }


    // ========================================================
    // 11. Diagnostics
    // ========================================================
    double minDepth = 0.0;
    double maxDepth = 0.0;

    cv::minMaxLoc(
        depth,
        &minDepth,
        &maxDepth
    );

    const double meanStrength =
        cv::mean(focusStrength)[0];

    const double meanDepth =
        cv::mean(depth)[0];


    std::cout
        << std::fixed
        << std::setprecision(4)
        << "  Original foreground ratio : "
        << GetForegroundRatio(fgMask)
        << "%\n";

    std::cout
        << "  Mean focus strength       : "
        << meanStrength
        << "\n";

    std::cout
        << "  Mean soft depth           : "
        << meanDepth
        << "\n";

    std::cout
        << "  Soft depth range          : "
        << minDepth
        << " ~ "
        << maxDepth
        << "\n";

    std::cout
        << "Completed: "
        << caseName
        << "\n";

    std::cout
        << "  Focus Strength : "
        << focusStrengthPath.string()
        << "\n";

    std::cout
        << "  Soft Depth     : "
        << depthPath.string()
        << "\n";

    std::cout
        << "  Transmission   : "
        << transmissionPath.string()
        << "\n";

    std::cout
        << "  Atmospheric    : "
        << resultPath.string()
        << "\n";

    std::cout
        << "  Left Light     : "
        << lightLeftPath.string()
        << "\n";

    std::cout
        << "  Right Light    : "
        << lightRightPath.string()
        << "\n";


    return true;
}




// ============================================================
// Web GUI mode
//
// Usage:
// level3-test.exe --web A B fused foreground background outputDir
//                 beta atmosphericLight lightX lightY intensity sigma
//
// This mode keeps the Level 1/2 outputs untouched and renders the
// finalized V3 soft-depth Level 3 result for one arbitrary image pair.
// ============================================================
float ParseFloatArgument(
    const char* text,
    const char* name,
    float minimum,
    float maximum)
{
    try {
        const float value = std::stof(text);

        if (!std::isfinite(value) || value < minimum || value > maximum) {
            throw std::out_of_range("range");
        }

        return value;
    }
    catch (...) {
        throw std::runtime_error(
            std::string("Invalid ") + name + " value"
        );
    }
}


bool ProcessWebCase(
    const fs::path& nearFocusPath,
    const fs::path& farFocusPath,
    const fs::path& fusedPath,
    const fs::path& fgMaskPath,
    const fs::path& bgMaskPath,
    const fs::path& outputDir,
    float beta,
    float atmosphericLight,
    float lightX,
    float lightY,
    float lightIntensity,
    float lightSigma)
{
    cv::Mat nearFocus = ImreadUnicode(nearFocusPath, cv::IMREAD_COLOR);
    cv::Mat farFocus = ImreadUnicode(farFocusPath, cv::IMREAD_COLOR);
    cv::Mat fused = ImreadUnicode(fusedPath, cv::IMREAD_COLOR);
    cv::Mat fgMask = ImreadUnicode(fgMaskPath, cv::IMREAD_GRAYSCALE);
    cv::Mat bgMask = ImreadUnicode(bgMaskPath, cv::IMREAD_GRAYSCALE);

    if (nearFocus.empty()) {
        throw std::runtime_error("Cannot read Level 3 source A image");
    }
    if (farFocus.empty()) {
        throw std::runtime_error("Cannot read Level 3 source B image");
    }
    if (fused.empty()) {
        throw std::runtime_error("Cannot read Level 3 fused image");
    }
    if (fgMask.empty() || bgMask.empty()) {
        throw std::runtime_error("Cannot read Level 3 masks");
    }

    if (
        nearFocus.size() != farFocus.size() ||
        nearFocus.size() != fused.size() ||
        nearFocus.size() != fgMask.size() ||
        nearFocus.size() != bgMask.size()
    ) {
        throw std::runtime_error("Level 3 image size mismatch");
    }

    fs::create_directories(outputDir);

    cv::threshold(fgMask, fgMask, 127, 255, cv::THRESH_BINARY);
    cv::threshold(bgMask, bgMask, 127, 255, cv::THRESH_BINARY);

    cv::Mat signedFocusDifference;
    cv::Mat focusStrength = MakeFocusStrengthMap(
        nearFocus,
        farFocus,
        &signedFocusDifference
    );

    constexpr float foregroundDepth = 0.25f;
    constexpr float backgroundDepth = 1.00f;

    cv::Mat depth = BuildSoftPseudoDepth(
        fgMask,
        bgMask,
        focusStrength,
        signedFocusDifference,
        foregroundDepth,
        backgroundDepth
    );

    // Finalized V3 smoothing: preserve continuous depth variation while
    // suppressing focus-measure texture noise.
    cv::GaussianBlur(
        depth,
        depth,
        cv::Size(15, 15),
        0
    );

    cv::Mat transmission;
    cv::exp(-beta * depth, transmission);

    cv::Mat fusedFloat;
    fused.convertTo(fusedFloat, CV_32FC3, 1.0 / 255.0);

    std::vector<cv::Mat> channels(3);
    cv::split(fusedFloat, channels);

    const cv::Mat oneMinusT = 1.0f - transmission;
    for (int c = 0; c < 3; ++c) {
        channels[c] =
            channels[c].mul(transmission) +
            atmosphericLight * oneMinusT;
    }

    cv::Mat level3Float;
    cv::merge(channels, level3Float);

    cv::Mat level3Result;
    level3Float.convertTo(level3Result, CV_8UC3, 255.0);

    cv::Mat virtualLightFloat = ApplyVirtualLight(
        level3Float,
        lightX,
        lightY,
        lightIntensity,
        lightSigma
    );

    cv::Mat virtualLightResult;
    virtualLightFloat.convertTo(
        virtualLightResult,
        CV_8UC3,
        255.0
    );

    const fs::path focusPath = outputDir / "result_focus_strength.png";
    const fs::path depthPath = outputDir / "result_soft_depth.png";
    const fs::path transmissionPath = outputDir / "result_transmission.png";
    const fs::path level3Path = outputDir / "result_level3.png";
    const fs::path lightPath = outputDir / "result_virtual_light.png";

    if (!SaveFloatGrayImage(focusPath, focusStrength) ||
        !SaveFloatGrayImage(depthPath, depth) ||
        !SaveFloatGrayImage(transmissionPath, transmission) ||
        !ImwriteUnicode(level3Path, level3Result) ||
        !ImwriteUnicode(lightPath, virtualLightResult))
    {
        throw std::runtime_error("Cannot save Level 3 web outputs");
    }

    double minDepth = 0.0;
    double maxDepth = 0.0;
    cv::minMaxLoc(depth, &minDepth, &maxDepth);

    std::cout
        << std::fixed
        << std::setprecision(4)
        << "LEVEL3_OK"
        << " meanDepth=" << cv::mean(depth)[0]
        << " minDepth=" << minDepth
        << " maxDepth=" << maxDepth
        << "\n";

    return true;
}


// ============================================================
// Main
// ============================================================
int main(int argc, char** argv)
{
    if (argc > 1) {
        if (std::string(argv[1]) != "--web" || argc != 14) {
            std::cerr
                << "Usage: level3-test --web A B fused foreground background outputDir "
                << "beta atmosphericLight lightX lightY intensity sigma\n";
            return 2;
        }

        try {
            const float beta = ParseFloatArgument(argv[8], "beta", 0.0f, 3.0f);
            const float atmosphericLight = ParseFloatArgument(argv[9], "atmosphericLight", 0.0f, 1.0f);
            const float lightX = ParseFloatArgument(argv[10], "lightX", 0.0f, 1.0f);
            const float lightY = ParseFloatArgument(argv[11], "lightY", 0.0f, 1.0f);
            const float lightIntensity = ParseFloatArgument(argv[12], "lightIntensity", 0.0f, 1.0f);
            const float lightSigma = ParseFloatArgument(argv[13], "lightSigma", 0.01f, 2.0f);

            ProcessWebCase(
                fs::path(argv[2]),
                fs::path(argv[3]),
                fs::path(argv[4]),
                fs::path(argv[5]),
                fs::path(argv[6]),
                fs::path(argv[7]),
                beta,
                atmosphericLight,
                lightX,
                lightY,
                lightIntensity,
                lightSigma
            );

            return 0;
        }
        catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }

    struct TestCase
    {
        std::string caseName;
        fs::path category;
    };


    // ========================================================
    // Full 12-case dataset validation
    // ========================================================
    const std::vector<TestCase> testCases = {

        // Smooth objects
        {"264", fs::u8path(u8"平滑物件")},
        {"512", fs::u8path(u8"平滑物件")},
        {"544", fs::u8path(u8"平滑物件")},
        {"561", fs::u8path(u8"平滑物件")},
        {"613", fs::u8path(u8"平滑物件")},
        {"621", fs::u8path(u8"平滑物件")},

        // Complex objects
        {"423", fs::u8path(u8"複雜物件")},
        {"431", fs::u8path(u8"複雜物件")},
        {"465", fs::u8path(u8"複雜物件")},
        {"469", fs::u8path(u8"複雜物件")},
        {"661", fs::u8path(u8"複雜物件")},
        {"704", fs::u8path(u8"複雜物件")}
    };


    int successCount =
        0;


    for (const TestCase& test : testCases) {
        if (
            ProcessCase(
                test.caseName,
                test.category
            )
        ) {
            ++successCount;
        }
    }


    std::cout
        << "\n========================================\n";

    std::cout
        << "Level 3 soft-depth V3 validation completed.\n";

    std::cout
        << "Successful cases: "
        << successCount
        << " / "
        << testCases.size()
        << "\n";

    std::cout
        << "========================================\n";


    return 0;
}
