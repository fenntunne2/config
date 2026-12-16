#pragma once

#include <string>
#include <vector>
#include <opencv2/opencv.hpp>

struct AppConfig {
    int port = 8090;
    std::string base_dir = "/config/allsky";
    std::string mqtt_host = "core-mosquitto";
    int mqtt_port = 1883;
    std::string mqtt_user = "fenntunne";
    std::string mqtt_pass = "ba37F3nt0n";
    std::string mqtt_topic = "allsky/preview";
};

// Timestamp & string helpers (main.cpp)
std::string current_timestamp_log();
std::string current_timestamp_utc_compact();
std::string current_timestamp_iso();
std::string format_session_timestamp(const std::string& clean_session);
std::string sanitize_name(const std::string& name);

// MQTT publishing (main.cpp)
void publish_preview_jpeg(const AppConfig& cfg, const std::vector<uchar>& jpg_bytes);

// FITS I/O (fits_io.cpp)
bool save_fits_file(const std::string& filepath, const cv::Mat& img,
                    double exptime, const std::string& imagetyp,
                    const std::string& skymode);
cv::Mat load_fits_file(const std::string& filepath);
bool save_fits_color(const std::string& filepath, const cv::Mat& bgr_16u, double total_exptime, const std::string& imagetyp, const std::string& skymode);
// Image processing & stacking (processing.cpp)
cv::Mat apply_dark_subtraction(const AppConfig& cfg, const cv::Mat& raw_bayer, double exptime);
void stack_night_burst(const AppConfig& cfg, const std::string& session_dir,
                       const std::string& clean_session, double exptime);
void process_preview(const AppConfig& cfg, cv::Mat img_array,
                     const std::string& clean_mode, const std::string& clean_session,
                     const std::string& session_dir, int frame, int total, double exptime);