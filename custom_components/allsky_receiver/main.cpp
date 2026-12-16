#include "allsky.hpp"
#include "httplib.h"
#include <mosquitto.h>
#include <filesystem>
#include <iostream>
#include <thread>
#include <ctime>
#include <cstdio>
#include <cstring>

namespace fs = std::filesystem;

std::string current_timestamp_log() {
    std::time_t now = std::time(nullptr);
    std::tm tm_local{};
    localtime_r(&now, &tm_local);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_local);
    return std::string(buf);
}

std::string current_timestamp_utc_compact() {
    std::time_t now = std::time(nullptr);
    std::tm tm_utc{};
    gmtime_r(&now, &tm_utc);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm_utc);
    return std::string(buf);
}

std::string current_timestamp_iso() {
    std::time_t now = std::time(nullptr);
    std::tm tm_utc{};
    gmtime_r(&now, &tm_utc);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return std::string(buf);
}

std::string format_session_timestamp(const std::string& clean_session) {
    std::time_t raw_time = 0;
    try {
        raw_time = static_cast<std::time_t>(std::stoll(clean_session));
    } catch (...) {
        raw_time = std::time(nullptr);
    }
    std::tm tm_local{};
    localtime_r(&raw_time, &tm_local);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d_%H-%M-%S", &tm_local);
    return std::string(buf);
}

std::string sanitize_name(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(c);
        else out.push_back('_');
    }
    size_t start = out.find_first_not_of('_');
    if (start == std::string::npos) return "default_session";
    size_t end = out.find_last_not_of('_');
    return out.substr(start, end - start + 1);
}

void publish_preview_jpeg(const AppConfig& cfg, const std::vector<uchar>& jpg_bytes) {
    struct mosquitto* mosq = mosquitto_new(nullptr, true, nullptr);
    if (!mosq) return;

    if (!cfg.mqtt_user.empty()) {
        mosquitto_username_pw_set(mosq, cfg.mqtt_user.c_str(), cfg.mqtt_pass.c_str());
    }

    if (mosquitto_connect(mosq, cfg.mqtt_host.c_str(), cfg.mqtt_port, 30) == MOSQ_ERR_SUCCESS) {
        mosquitto_loop_start(mosq);
        int mid = 0;
        int rc = mosquitto_publish(mosq, &mid, cfg.mqtt_topic.c_str(),
                                   static_cast<int>(jpg_bytes.size()),
                                   jpg_bytes.data(), 0, true);
        if (rc == MOSQ_ERR_SUCCESS) {
            std::cout << "[" << current_timestamp_log() << "] Published " << jpg_bytes.size()
                      << " byte preview to " << cfg.mqtt_topic << std::endl;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        mosquitto_disconnect(mosq);
        mosquitto_loop_stop(mosq, false);
    } else {
        std::cerr << "[" << current_timestamp_log() << "] MQTT connect failed to "
                  << cfg.mqtt_host << ":" << cfg.mqtt_port << std::endl;
    }
    mosquitto_destroy(mosq);
}

static int get_param_int(const httplib::Request& req, const char* key, int def_val) {
    if (!req.has_param(key)) return def_val;
    try { return std::stoi(req.get_param_value(key)); } catch (...) { return def_val; }
}

static double get_param_double(const httplib::Request& req, const char* key, double def_val) {
    if (!req.has_param(key)) return def_val;
    try { return std::stod(req.get_param_value(key)); } catch (...) { return def_val; }
}

int main(int argc, char* argv[]) {
    AppConfig cfg;
    if (argc > 1) cfg.port = std::stoi(argv[1]);
    if (argc > 2) cfg.base_dir = argv[2];
    if (argc > 3) cfg.mqtt_host = argv[3];
    if (argc > 4) cfg.mqtt_port = std::stoi(argv[4]);
    if (argc > 5) cfg.mqtt_user = argv[5];
    if (argc > 6) cfg.mqtt_pass = argv[6];
    if (argc > 7) cfg.mqtt_topic = argv[7];

    fs::create_directories(cfg.base_dir);
    mosquitto_lib_init();

    httplib::Server svr;
    svr.set_payload_max_length(32 * 1024 * 1024);

    svr.Post("/upload", [&cfg](const httplib::Request& req, httplib::Response& res) {
        int w = get_param_int(req, "w", 2560);
        int h = get_param_int(req, "h", 1920);
        std::string type = req.has_param("type") ? req.get_param_value("type") : "light";
        std::string mode = req.has_param("mode") ? req.get_param_value("mode") : "day";
        std::string session = req.has_param("session") ? req.get_param_value("session") : "default_session";
        int frame = get_param_int(req, "frame", 1);
        int total = get_param_int(req, "total", 1);
        double exp = get_param_double(req, "exp", 0.0);

        size_t expected_8 = static_cast<size_t>(w) * h;
        size_t expected_16 = expected_8 * 2;
        const std::string& body = req.body;

        cv::Mat img_array;
        if (body.size() == expected_8) {
            img_array = cv::Mat(h, w, CV_8U);
            std::memcpy(img_array.data, body.data(), expected_8);
        } else if (body.size() == expected_16) {
            img_array = cv::Mat(h, w, CV_16U);
            std::memcpy(img_array.data, body.data(), expected_16);
        } else {
            res.status = 400;
            res.set_content("Unexpected payload size for given w x h", "text/plain");
            return;
        }

        std::string clean_session = sanitize_name(session);
        std::string clean_type = sanitize_name(type);
        for (char& c : clean_type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        std::string mode_lower = mode;
        for (char& c : mode_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string clean_mode = (mode_lower == "night") ? "night" : "day";

        fs::path target_dir = fs::path(cfg.base_dir) / clean_mode / clean_session;
        fs::create_directories(target_dir);

        char fname[128];
        std::snprintf(fname, sizeof(fname), "%s_%02d_of_%02d_%s.fits",
                      clean_type.c_str(), frame, total, current_timestamp_utc_compact().c_str());
        fs::path filepath = target_dir / fname;

        std::string imagetyp_upper = clean_type;
        for (char& c : imagetyp_upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::string skymode_upper = (clean_mode == "night") ? "NIGHT" : "DAY";

        save_fits_file(filepath.string(), img_array, exp, imagetyp_upper, skymode_upper);

        std::thread([cfg, img_array, clean_mode, clean_session,
                     sdir = target_dir.string(), frame, total, exp]() {
            process_preview(cfg, img_array, clean_mode, clean_session, sdir, frame, total, exp);
        }).detach();

        res.status = 200;
        res.set_content("{\"status\":\"ok\"}", "application/json");
    });

    std::cout << "[" << current_timestamp_log() << "] Listening on 0.0.0.0:" << cfg.port << std::endl;
    
    // Re-run dark subtraction, debanding, stacking, and stretch on an existing session folder
    // curl -X POST "http://127.0.0<SESSION_FOLDER_NAME>&exp=8.12"
    
    svr.Post("/restack", [&cfg](const httplib::Request& req, httplib::Response& res) {
        std::string session = req.has_param("session") ? sanitize_name(req.get_param_value("session")) : "";
        double exp = get_param_double(req, "exp", 8.12);
        fs::path sdir = fs::path(cfg.base_dir) / "night" / session;

        if (session.empty() || !fs::exists(sdir)) {
            res.status = 404;
            res.set_content("Session folder not found", "text/plain");
            return;
        }

        // Run stack_night_burst in background thread using existing light_*.fits files
        std::thread([cfg, dir = sdir.string(), session, exp]() {
            stack_night_burst(cfg, dir, session, exp);
        }).detach();

        res.status = 200;
        res.set_content("{\"status\":\"restacking\"}", "application/json");
    });
    svr.listen("0.0.0.0", cfg.port);

    mosquitto_lib_cleanup();
    return 0;
}