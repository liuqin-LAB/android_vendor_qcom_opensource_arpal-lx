/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PAL_CirrusCalibration"

#include "CirrusCalibration.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>
#include <tinyalsa/asoundlib.h>

int applyCirrusCalibration(unsigned int card, const char* path) {
    constexpr unsigned int maxChannels = 8;
    constexpr uint32_t minResistance = 7728;
    constexpr uint32_t maxResistance = 10454;
    std::array<uint32_t, maxChannels> resistance{};
    std::unique_ptr<FILE, int (*)(FILE*)> file(fopen(path, "rb"), fclose);
    if (!file) {
        if (errno == ENOENT) {
            return 0;
        }
        const int error = errno;
        ALOGE("Cannot open %s: %s", path, strerror(error));
        return -error;
    }

    struct stat info{};
    if (fstat(fileno(file.get()), &info)) {
        return -errno;
    }
    const auto channels = info.st_size / sizeof(uint32_t);
    if (info.st_size % sizeof(uint32_t) ||
        (channels != 1 && channels != 2 && channels != 4 && channels != 8)) {
        ALOGE("Invalid calibration length: %lld", static_cast<long long>(info.st_size));
        return -EINVAL;
    }
    if (fread(resistance.data(), sizeof(uint32_t), channels, file.get()) != channels) {
        ALOGE("Cannot read calibration values");
        return -EIO;
    }
    for (unsigned int i = 0; i < channels; ++i) {
        if (resistance[i] < minResistance || resistance[i] > maxResistance) {
            ALOGE("Invalid resistance for channel %u: %u", i, resistance[i]);
            return -EINVAL;
        }
    }

    std::vector<std::vector<std::string>> layouts;
    switch (channels) {
    case 1:
        layouts = {{"SPK "}};
        break;
    case 2:
        layouts = {{"T ", "B "}};
        break;
    case 4:
        layouts = {{"TL ", "TH ", "BL ", "BH "}, {"TL ", "TR ", "BL ", "BR "}};
        break;
    case 8:
        layouts = {{"TLH ", "TRH ", "BLH ", "BRH ", "TLL ", "TRL ", "BLL ", "BRL "}};
        break;
    }

    for (unsigned int attempt = 0; attempt < 300; ++attempt) {
        // tinyalsa caches controls at open; reopen to observe late codec registration.
        std::unique_ptr<struct mixer, decltype(&mixer_close)> mixer(mixer_open(card), mixer_close);
        if (mixer) {
            for (const auto& prefixes : layouts) {
                std::array<struct mixer_ctl*, maxChannels> controls{};
                unsigned int i;
                for (i = 0; i < channels; ++i) {
                    const std::string firmware = prefixes[i] + "DSP1 Firmware";
                    if (!mixer_get_ctl_by_name(mixer.get(), firmware.c_str())) {
                        break;
                    }
                    for (const char* suffix : {"Calibration Resistance", "DSP Set CAL_R"}) {
                        const std::string name = prefixes[i] + suffix;
                        controls[i] = mixer_get_ctl_by_name(mixer.get(), name.c_str());
                        if (controls[i]) {
                            break;
                        }
                    }
                    if (!controls[i]) {
                        break;
                    }
                }
                if (i != channels) {
                    continue;
                }
                for (i = 0; i < channels; ++i) {
                    if (mixer_ctl_set_value(controls[i], 0, resistance[i])) {
                        ALOGE("Cannot set resistance for channel %u", i);
                        return -EIO;
                    }
                }
                property_set("vendor.audio.crus.smartpa.inited", "true");
                return 0;
            }
        }
        mixer.reset();
        if (attempt + 1 < 300) {
            usleep(100000);
        }
    }
    ALOGE("Cirrus mixer controls did not become ready");
    return -ETIMEDOUT;
}
