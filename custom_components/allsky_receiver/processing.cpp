#include "allsky.hpp"
#include <filesystem>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <mutex>
#include <cmath>
#include <cstdio>

namespace fs = std::filesystem;

// Subtract matching master dark from /config/allsky/darks/ (cached in RAM until file mtime changes)
cv::Mat apply_dark_subtraction(const AppConfig& cfg, const cv::Mat& raw_bayer, double exptime) {
    char fname[64];
    std::snprintf(fname, sizeof(fname), "masterDark_BIN-1_2560x1920_EXPOSURE-%.2fs.fits", exptime);
    fs::path dark_path = fs::path(cfg.base_dir) / "darks" / fname;

    if (!fs::exists(dark_path)) return raw_bayer;

    static std::mutex dark_mtx;
    static cv::Mat cached_dark;
    static std::string cached_path;
    static fs::file_time_type cached_mtime;

    std::lock_guard<std::mutex> lock(dark_mtx);
    std::error_code ec;
    auto mtime = fs::last_write_time(dark_path, ec);

    // Reload master dark from disk only on first run or when replaced/updated
    if (cached_dark.empty() || cached_path != dark_path.string() || (!ec && mtime != cached_mtime)) {
        cv::Mat loaded = load_fits_file(dark_path.string());
        if (loaded.empty()) return raw_bayer;
        cached_dark = loaded;
        cached_path = dark_path.string();
        cached_mtime = mtime;
        std::cout << "[" << current_timestamp_log() << "] Loaded master dark: "
                  << dark_path.string() << std::endl;
    }

    if (cached_dark.size() != raw_bayer.size() || cached_dark.type() != raw_bayer.type()) {
        std::cerr << "[" << current_timestamp_log()
                  << "] Skipping dark subtraction: size/bit-depth mismatch" << std::endl;
        return raw_bayer;
    }

    cv::Mat calibrated;
    cv::subtract(raw_bayer, cached_dark, calibrated);
    return calibrated;
}

// Compute low/high stretch percentiles inside a center circular ROI so bright horizon lights
// along the edges of the fisheye circle do not hold down the sky contrast.
static void compute_percentiles_bgr(const cv::Mat& bgr_32f, double p_low, double p_high,
                                    float& out_low, float& out_high, double roi_radius_frac = 0.45) {
    int rows = bgr_32f.rows, cols = bgr_32f.cols;
    float cx = cols * 0.5f, cy = rows * 0.5f;
    float max_r = static_cast<float>(std::min(rows, cols)) * static_cast<float>(roi_radius_frac);
    float max_r2 = max_r * max_r;

    std::vector<float> vals;
    vals.reserve(static_cast<size_t>(3.1416f * max_r2 * 3.0f));

    for (int r = 0; r < rows; ++r) {
        float dy = r - cy, dy2 = dy * dy;
        if (dy2 > max_r2) continue; // Skip rows completely outside the sky circle
        const float* row_ptr = bgr_32f.ptr<float>(r);
        for (int c = 0; c < cols; ++c) {
            float dx = c - cx;
            if (dx * dx + dy2 <= max_r2) {
                int idx = c * 3;
                vals.push_back(row_ptr[idx]);
                vals.push_back(row_ptr[idx + 1]);
                vals.push_back(row_ptr[idx + 2]);
            }
        }
    }
    if (vals.empty()) return;

    size_t count = vals.size();
    size_t idx_low = static_cast<size_t>((p_low / 100.0) * (count - 1));
    size_t idx_high = static_cast<size_t>((p_high / 100.0) * (count - 1));
    std::nth_element(vals.begin(), vals.begin() + idx_low, vals.end());
    out_low = vals[idx_low];
    std::nth_element(vals.begin() + idx_low, vals.begin() + idx_high, vals.end());
    out_high = vals[idx_high];
}

// Star-align subframe to reference using ORB, rejecting wild transforms (>2 deg or >20 px)
static cv::Mat align_to_reference(const cv::Mat& src_bgr_32f, const cv::Mat& ref_gray_8u) {
    cv::Mat src_8u, src_gray;
    src_bgr_32f.convertTo(src_8u, CV_8U);
    cv::cvtColor(src_8u, src_gray, cv::COLOR_BGR2GRAY);

    auto orb = cv::ORB::create(300);
    std::vector<cv::KeyPoint> kp1, kp2;
    cv::Mat desc1, desc2;
    orb->detectAndCompute(src_gray, cv::noArray(), kp1, desc1);
    orb->detectAndCompute(ref_gray_8u, cv::noArray(), kp2, desc2);
    if (desc1.empty() || desc2.empty() || kp1.size() < 6 || kp2.size() < 6) return src_bgr_32f;

    cv::BFMatcher matcher(cv::NORM_HAMMING, true);
    std::vector<cv::DMatch> matches;
    matcher.match(desc1, desc2, matches);
    if (matches.size() < 6) return src_bgr_32f;

    std::vector<cv::Point2f> pts_src, pts_ref;
    for (const auto& m : matches) {
        pts_src.push_back(kp1[m.queryIdx].pt);
        pts_ref.push_back(kp2[m.trainIdx].pt);
    }

    cv::Mat inliers, M = cv::estimateAffinePartial2D(pts_src, pts_ref, inliers, cv::RANSAC, 3.0);
    if (M.empty() || cv::countNonZero(inliers) < 8) return src_bgr_32f;

    // Sanity-check scale, rotation, and translation against physical sky drift limits
    double a = M.at<double>(0, 0), b = M.at<double>(0, 1);
    double tx = M.at<double>(0, 2), ty = M.at<double>(1, 2);
    double scale = std::hypot(a, b);
    double angle_deg = std::abs(std::atan2(b, a) * 180.0 / 3.14159265);
    if (std::abs(scale - 1.0) > 0.02 || angle_deg > 2.0 || std::hypot(tx, ty) > 20.0) {
        return src_bgr_32f;
    }

    cv::Mat warped;
    cv::warpAffine(src_bgr_32f, warped, M, src_bgr_32f.size(), cv::INTER_LINEAR, cv::BORDER_REFLECT);
    return warped;
}

// Sub-ADU vertical column debanding in float32 space before debayering.
// Measures central sky rows (15%..85%) so bright horizon edges do not skew column medians.
static void deband_columns_bayer_32f(cv::Mat& bayer_32f) {
    int rows = bayer_32f.rows, cols = bayer_32f.cols;
    int r_start = static_cast<int>(rows * 0.15);
    int r_end = static_cast<int>(rows * 0.85);
    std::vector<float> col_med(cols, 0.0f);
    std::vector<float> col_vals((r_end - r_start) / 2 + 2);

    // Process even (p=0) and odd (p=1) rows separately to preserve Bayer color phase
    for (int p = 0; p < 2; ++p) {
        int start = r_start + ((r_start % 2 == p) ? 0 : 1);
        for (int c = 0; c < cols; ++c) {
            int n = 0;
            for (int r = start; r < r_end; r += 2) col_vals[n++] = bayer_32f.at<float>(r, c);
            if (n == 0) continue;
            std::nth_element(col_vals.begin(), col_vals.begin() + n / 2, col_vals.begin() + n);
            col_med[c] = col_vals[n / 2];
        }
         // Smooth across same-color columns (+/-32 px), strictly clamped at the sensor's
        // center readout split (cols / 2) so left and right halves do not bleed across the seam.
        int half = cols / 2;
        for (int c = 0; c < cols; ++c) {
            int min_c = (c < half) ? (c % 2) : (half + (c % 2));
            int max_c = (c < half) ? (half - 1) : (cols - 1);
            int c0 = std::max(min_c, c - 32);
            int c1 = std::min(max_c, c + 32);
            float sum = 0.0f;
            int cnt = 0;
            for (int k = c0; k <= c1; k += 2) { sum += col_med[k]; cnt++; }
            float diff = col_med[c] - (sum / std::max(1, cnt));
            for (int r = p; r < rows; r += 2) {
                bayer_32f.at<float>(r, c) = std::max(0.0f, bayer_32f.at<float>(r, c) - diff);
            }
        }
    }
}

static bool write_jpeg_file(const std::string& path, const std::vector<uchar>& buf) {
    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(buf.data()), buf.size());
    return ofs.good();
}

void stack_night_burst(const AppConfig& cfg, const std::string& session_dir,
                       const std::string& clean_session, double exptime) {
    // 1. Collect and sort all raw light_*.fits subframes in this night session folder
    std::vector<fs::path> fits_paths;
    if (!fs::exists(session_dir)) return;
    for (const auto& entry : fs::directory_iterator(session_dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".fits" &&
            entry.path().filename().string().rfind("light_", 0) == 0) {
            fits_paths.push_back(entry.path());
        }
    }
    if (fits_paths.empty()) return;
    std::sort(fits_paths.begin(), fits_paths.end());

    std::cout << "[" << current_timestamp_log() << "] Stacking " << fits_paths.size()
              << " night frames for session " << clean_session << "..." << std::endl;

    // 2. Dark-subtract, float32 column-deband, and debayer each raw subframe
    std::vector<cv::Mat> debayered;
    for (const auto& p : fits_paths) {
        cv::Mat raw = load_fits_file(p.string());
        if (raw.empty()) continue;
        raw = apply_dark_subtraction(cfg, raw, exptime);

        cv::Mat raw_8, raw_32f, bgr_32f;
        if (raw.depth() == CV_16U) raw.convertTo(raw_8, CV_8U, 0.25);
        else raw_8 = raw.clone();

        // Promote to float32 for sub-ADU column debanding, then convert to 16-bit (x256)
        // so OpenCV's demosaicing keeps full fractional precision while using CV_16U.
        raw_8.convertTo(raw_32f, CV_32F);
        deband_columns_bayer_32f(raw_32f);
        cv::Mat raw_16u, bgr_16u;
        raw_32f.convertTo(raw_16u, CV_16U, 256.0);
        cv::cvtColor(raw_16u, bgr_16u, cv::COLOR_BayerRG2BGR);
        bgr_16u.convertTo(bgr_32f, CV_32F, 1.0 / 256.0);
        debayered.push_back(bgr_32f);
    }
    if (debayered.empty()) return;

    // 3. Star-align frames 2..N onto frame 1 using constrained ORB + RANSAC
    std::vector<cv::Mat> aligned = { debayered[0] };
    if (debayered.size() > 1) {
        cv::Mat ref_8u, ref_gray;
        debayered[0].convertTo(ref_8u, CV_8U);
        cv::cvtColor(ref_8u, ref_gray, cv::COLOR_BGR2GRAY);
        for (size_t i = 1; i < debayered.size(); ++i) {
            aligned.push_back(align_to_reference(debayered[i], ref_gray));
        }
    }

    // 4. Pixel-by-pixel sigma-clipped mean stack across all aligned frames
    int rows = aligned[0].rows, cols = aligned[0].cols;
    size_t n_frames = aligned.size();
    cv::Mat stacked(rows, cols, CV_32FC3);
    std::vector<float> vals(n_frames), svals(n_frames);

    for (int r = 0; r < rows; ++r) {
        float* out_row = stacked.ptr<float>(r);
        for (int c = 0; c < cols * 3; ++c) {
            for (size_t f = 0; f < n_frames; ++f) vals[f] = aligned[f].ptr<float>(r)[c];
            if (n_frames == 1) { out_row[c] = vals[0]; continue; }

            svals = vals;
            std::sort(svals.begin(), svals.end());
            float med = (n_frames % 2) ? svals[n_frames / 2]
                                       : 0.5f * (svals[n_frames / 2 - 1] + svals[n_frames / 2]);

            double sum = 0.0, sq = 0.0;
            for (float v : vals) { sum += v; sq += static_cast<double>(v) * v; }
            double mean = sum / n_frames;
            double thresh = 2.5 * std::sqrt(std::max(0.0, (sq / n_frames) - (mean * mean))) + 1.0;

            double csum = 0.0;
            for (float v : vals) csum += (std::abs(v - med) <= thresh) ? v : med;
            out_row[c] = static_cast<float>(csum / n_frames);
        }
    }

    // 5. Save linear, unstretched 16-bit color FITS to /config/allsky/stacked/ (scaled x256)
    cv::Mat stacked_16u;
    stacked.convertTo(stacked_16u, CV_16U, 256.0);
    fs::path sdir = fs::path(cfg.base_dir) / "stacked";
    fs::create_directories(sdir);
    fs::path stacked_fits = sdir / ("stacked_" + format_session_timestamp(clean_session) + ".fits");
    if (save_fits_color(stacked_fits.string(), stacked_16u, exptime * n_frames, "MASTER LIGHT", "NIGHT")) {
        std::cout << "[" << current_timestamp_log() << "] Saved stacked FITS -> "
                  << stacked_fits.string() << std::endl;
    }

    // 6. Auto-stretch center sky median (48%) -> 99.8% white point with 45-ADU floor + 1.4 gamma
    float p1 = 0.0f, p998 = 255.0f;
    compute_percentiles_bgr(stacked, 48.0, 99.8, p1, p998);
    float span = std::max(45.0f, p998 - p1);
    float scale = 255.0f / span;
    cv::Mat out_8(rows, cols, CV_8UC3);
    for (int r = 0; r < rows; ++r) {
        const float* s_row = stacked.ptr<float>(r);
        uchar* d_row = out_8.ptr<uchar>(r);
        for (int c = 0; c < cols * 3; ++c) {
            float v = std::clamp((s_row[c] - p1) * scale, 0.0f, 255.0f);
            d_row[c] = cv::saturate_cast<uchar>(std::pow(v / 255.0f, 1.0f / 1.4f) * 255.0f);
        }
    }

    // 7. Smooth JPEG preview & neutralize RGB color speckle in the dark sky floor (< 45 luma)
    //    while keeping bright stars, clouds, and horizon lights at full color saturation.
    cv::Mat smooth_8;
    cv::bilateralFilter(out_8, smooth_8, 7, 35.0, 35.0);

    for (int r = 0; r < rows; ++r) {
        uchar* row = smooth_8.ptr<uchar>(r);
        for (int c = 0; c < cols; ++c) {
            int idx = c * 3;
            float b = row[idx], g = row[idx + 1], red = row[idx + 2];
            float luma = 0.114f * b + 0.587f * g + 0.299f * red;
            if (luma < 45.0f) {
                // Smoothly blend color saturation from 0% at black (luma=0) to 100% at luma=45
                float sat = luma / 45.0f;
                row[idx]     = cv::saturate_cast<uchar>(luma + (b - luma) * sat);
                row[idx + 1] = cv::saturate_cast<uchar>(luma + (g - luma) * sat);
                row[idx + 2] = cv::saturate_cast<uchar>(luma + (red - luma) * sat);
            }
        }
    }

    std::vector<uchar> jpg_buf;
    if (cv::imencode(".jpg", smooth_8, jpg_buf, {cv::IMWRITE_JPEG_QUALITY, 88})) {
        fs::path tdir = fs::path(cfg.base_dir) / "timelapse";
        fs::create_directories(tdir);
        fs::path out_jpg = tdir / (format_session_timestamp(clean_session) + "_00.jpg");
        if (write_jpeg_file(out_jpg.string(), jpg_buf)) {
            std::cout << "[" << current_timestamp_log() << "] Saved stacked night frame -> "
                      << out_jpg.string() << std::endl;
        }
        publish_preview_jpeg(cfg, jpg_buf);
    }
}

// Process single frames (daytime frames immediately; night bursts wait for final frame)
void process_preview(const AppConfig& cfg, cv::Mat img_array,
                     const std::string& clean_mode, const std::string& clean_session,
                     const std::string& session_dir, int frame, int total, double exptime) {
    try {
        if (clean_mode == "night" && total > 1) {
            if (frame >= total) {
                stack_night_burst(cfg, session_dir, clean_session, exptime);
            }
            return;
        }

        cv::Mat calibrated = (clean_mode == "night")
            ? apply_dark_subtraction(cfg, img_array, exptime)
            : img_array;

        cv::Mat preview_8, bgr, preview_img;
        if (calibrated.depth() == CV_16U) calibrated.convertTo(preview_8, CV_8U, 0.25);
        else preview_8 = calibrated.clone();
        cv::cvtColor(preview_8, bgr, cv::COLOR_BayerRG2BGR);

        if (clean_mode == "night") {
            cv::Mat bgr_32f;
            bgr.convertTo(bgr_32f, CV_32F);
            float p1 = 0.0f, p99 = 255.0f;
            compute_percentiles_bgr(bgr_32f, 48.0, 99.5, p1, p99);
            float span = std::max(45.0f, p99 - p1);
            bgr_32f.convertTo(preview_img, CV_8U, 255.0 / span, -p1 * 255.0 / span);
        } else {
            // Daytime white-balance + 2.2 sRGB gamma curve
            std::vector<cv::Mat> ch(3);
            cv::split(bgr, ch);
            ch[0].convertTo(ch[0], CV_8U, 1.35);
            ch[2].convertTo(ch[2], CV_8U, 1.45);
            cv::Mat balanced, lut(1, 256, CV_8U);
            cv::merge(ch, balanced);
            uchar* p = lut.ptr();
            for (int i = 0; i < 256; ++i) p[i] = cv::saturate_cast<uchar>(std::pow(i / 255.0, 1.0 / 2.2) * 255.0);
            cv::LUT(balanced, lut, preview_img);
        }

        std::vector<uchar> jpg_buf;
        if (cv::imencode(".jpg", preview_img, jpg_buf, {cv::IMWRITE_JPEG_QUALITY, 88})) {
            if (clean_mode == "day") {
                fs::path tdir = fs::path(cfg.base_dir) / "timelapse";
                fs::create_directories(tdir);
                char fname[64];
                std::snprintf(fname, sizeof(fname), "%s_%02d.jpg", format_session_timestamp(clean_session).c_str(), frame);
                fs::path jpg_path = tdir / fname;
                if (write_jpeg_file(jpg_path.string(), jpg_buf)) {
                    std::cout << "[" << current_timestamp_log() << "] Saved timelapse frame "
                              << jpg_path.string() << std::endl;
                }
            }
            publish_preview_jpeg(cfg, jpg_buf);
        }
    } catch (const std::exception& e) {
        std::cerr << "[" << current_timestamp_log() << "] ERROR in process_preview: " << e.what() << std::endl;
    }
}
