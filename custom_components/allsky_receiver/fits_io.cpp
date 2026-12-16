#include "allsky.hpp"
#include <fitsio.h>
#include <iostream>

static void log_fits_error(int status, const std::string& context) {
    char err_text[FLEN_STATUS];
    fits_get_errstatus(status, err_text);
    std::cerr << "[" << current_timestamp_log() << "] FITS ERROR (" << context << "): "
              << err_text << " (" << status << ")" << std::endl;
}

bool save_fits_file(const std::string& filepath, const cv::Mat& img,
                    double exptime, const std::string& imagetyp,
                    const std::string& skymode) {
    fitsfile* fptr = nullptr;
    int status = 0;

    std::string bang_path = "!" + filepath;
    if (fits_create_file(&fptr, bang_path.c_str(), &status)) {
        log_fits_error(status, "create_file");
        return false;
    }

    int bitpix = (img.depth() == CV_16U) ? USHORT_IMG : BYTE_IMG;
    int datatype = (img.depth() == CV_16U) ? TUSHORT : TBYTE;
    long naxes[2] = { img.cols, img.rows };

    if (fits_create_img(fptr, bitpix, 2, naxes, &status)) {
        log_fits_error(status, "create_img");
        fits_close_file(fptr, &status);
        return false;
    }

    std::string date_obs = current_timestamp_iso();
    fits_update_key(fptr, TSTRING, "DATE-OBS", const_cast<char*>(date_obs.c_str()), "UTC observation time", &status);
    fits_update_key(fptr, TDOUBLE, "EXPTIME", &exptime, "Exposure time in seconds", &status);
    fits_update_key(fptr, TDOUBLE, "EXPOSURE", &exptime, "Exposure time in seconds", &status);
    fits_update_key(fptr, TSTRING, "IMAGETYP", const_cast<char*>(imagetyp.c_str()), "Image type", &status);
    fits_update_key(fptr, TSTRING, "SKYMODE", const_cast<char*>(skymode.c_str()), "Sky mode", &status);

    cv::Mat contiguous = img.isContinuous() ? img : img.clone();
    long fpixel[2] = { 1, 1 };
    long nelements = static_cast<long>(contiguous.cols) * contiguous.rows;

    if (fits_write_pix(fptr, datatype, fpixel, nelements, contiguous.data, &status)) {
        log_fits_error(status, "write_pix");
        fits_close_file(fptr, &status);
        return false;
    }

    fits_close_file(fptr, &status);
    return status == 0;
}

bool save_fits_color(const std::string& filepath, const cv::Mat& bgr_16u,
                     double total_exptime, const std::string& imagetyp,
                     const std::string& skymode) {
    fitsfile* fptr = nullptr;
    int status = 0;
    std::string bang_path = "!" + filepath;
    if (fits_create_file(&fptr, bang_path.c_str(), &status)) return false;

    long naxes[3] = { bgr_16u.cols, bgr_16u.rows, 3 };
    if (fits_create_img(fptr, USHORT_IMG, 3, naxes, &status)) {
        fits_close_file(fptr, &status);
        return false;
    }

    std::string date_obs = current_timestamp_iso();
    fits_update_key(fptr, TSTRING, "DATE-OBS", const_cast<char*>(date_obs.c_str()), "UTC observation time", &status);
    fits_update_key(fptr, TDOUBLE, "EXPTIME", &total_exptime, "Total stacked exposure (s)", &status);
    fits_update_key(fptr, TSTRING, "IMAGETYP", const_cast<char*>(imagetyp.c_str()), "Image type", &status);
    fits_update_key(fptr, TSTRING, "SKYMODE", const_cast<char*>(skymode.c_str()), "Sky mode", &status);

    std::vector<cv::Mat> ch(3);
    cv::split(bgr_16u, ch); // ch[0]=B, ch[1]=G, ch[2]=R
    cv::Mat planes[3] = { ch[2], ch[1], ch[0] }; // R, G, B order for FITS
    long npix = static_cast<long>(bgr_16u.cols) * bgr_16u.rows;
    for (int p = 0; p < 3; ++p) {
        cv::Mat c = planes[p].isContinuous() ? planes[p] : planes[p].clone();
        long fpixel[3] = { 1, 1, p + 1 };
        fits_write_pix(fptr, TUSHORT, fpixel, npix, c.data, &status);
    }

    fits_close_file(fptr, &status);
    return status == 0;
}

cv::Mat load_fits_file(const std::string& filepath) {
    fitsfile* fptr = nullptr;
    int status = 0;

    if (fits_open_file(&fptr, filepath.c_str(), READONLY, &status)) {
        log_fits_error(status, "open_file: " + filepath);
        return cv::Mat();
    }

    int bitpix = 0, naxis = 0;
    long naxes[2] = { 0, 0 };
    if (fits_get_img_param(fptr, 2, &bitpix, &naxis, naxes, &status) || naxis < 2) {
        log_fits_error(status, "get_img_param");
        fits_close_file(fptr, &status);
        return cv::Mat();
    }

    int cv_type = (bitpix == USHORT_IMG || bitpix == SHORT_IMG) ? CV_16U : CV_8U;
    int fits_type = (cv_type == CV_16U) ? TUSHORT : TBYTE;

    cv::Mat img(static_cast<int>(naxes[1]), static_cast<int>(naxes[0]), cv_type);
    long fpixel[2] = { 1, 1 };
    long nelements = naxes[0] * naxes[1];

    if (fits_read_pix(fptr, fits_type, fpixel, nelements, nullptr, img.data, nullptr, &status)) {
        log_fits_error(status, "read_pix");
        fits_close_file(fptr, &status);
        return cv::Mat();
    }

    fits_close_file(fptr, &status);
    return img;
}