// SPDX-License-Identifier: GPL-3.0-only
#include "gnss_presentation.hpp"
#include <algorithm>
#include <cstdio>

namespace field_ui {
void present_receiver_measurements(Surface& surface, const field::gnss::Snapshot* snapshot,
                                   const char* status) {
    if (status) surface.note(status);
    if (!snapshot) {
        surface.note("Receiver measurements unavailable; no satellite or fix values are invented.");
        return;
    }
    char text[192];
    std::snprintf(text, sizeof(text), "Receiver %s / measurements %s%s",
        snapshot->powered ? "powered" : "off", snapshot->has_data ? "received" : "not received",
        snapshot->stale ? " / stale" : "");
    surface.note(text);
    if (snapshot->gga.present) {
        const auto& gga = snapshot->gga;
        if (gga.quality) {
            std::snprintf(text, sizeof(text), "%.2s GGA fix-quality code: %u%s",
                gga.talker.data(), static_cast<unsigned>(*gga.quality), gga.stale ? " / stale" : "");
            surface.note(text);
        } else surface.note("GGA fix quality unknown");
        if (gga.satellites_used) {
            std::snprintf(text, sizeof(text), "Receiver-reported satellites used: %u",
                static_cast<unsigned>(*gga.satellites_used));
            surface.note(text);
        } else surface.note("Satellites used unknown");
        if (gga.hdop) {
            std::snprintf(text, sizeof(text), "Receiver-reported HDOP: %.2f", static_cast<double>(*gga.hdop));
            surface.note(text);
        } else surface.note("HDOP unknown");
    } else surface.note("No GGA solution measurements received");
    for (std::size_t i = 0; i < std::min(snapshot->gsa_count, snapshot->gsa.size()); ++i) {
        const auto& gsa = snapshot->gsa[i];
        if (gsa.fix_dimension) {
            std::snprintf(text, sizeof(text), "%.2s GSA fix-dimension code: %u%s",
                gsa.talker.data(), static_cast<unsigned>(*gsa.fix_dimension), gsa.stale ? " / stale" : "");
            surface.note(text);
        }
        if (gsa.pdop || gsa.hdop || gsa.vdop) {
            char pdop[24] = "unknown", hdop[24] = "unknown", vdop[24] = "unknown";
            if (gsa.pdop) std::snprintf(pdop, sizeof(pdop), "%.2f", static_cast<double>(*gsa.pdop));
            if (gsa.hdop) std::snprintf(hdop, sizeof(hdop), "%.2f", static_cast<double>(*gsa.hdop));
            if (gsa.vdop) std::snprintf(vdop, sizeof(vdop), "%.2f", static_cast<double>(*gsa.vdop));
            std::snprintf(text, sizeof(text), "PDOP %s / HDOP %s / VDOP %s", pdop, hdop, vdop);
            surface.note(text);
        }
    }
    std::snprintf(text, sizeof(text), "NMEA accepted %lu / checksum errors %lu / malformed %lu",
        static_cast<unsigned long>(snapshot->counters.valid_sentences),
        static_cast<unsigned long>(snapshot->counters.checksum_errors),
        static_cast<unsigned long>(snapshot->counters.malformed_sentences));
    surface.note(text);
    surface.route("Satellite measurements", Route::Satellites);
    surface.note("Receiver diagnostics do not change UTC, manual time or the 24/48-hour sync policy.");
}
void present_satellite_measurements(Surface& surface, const field::gnss::Snapshot* snapshot,
                                    std::size_t page) {
    if (!snapshot) {
        surface.note("Satellite measurements unavailable");
        return;
    }
    const auto count = std::min(snapshot->satellite_count, snapshot->satellites.size());
    const auto pages = std::max<std::size_t>(1, (count + 7) / 8);
    page = std::min(page, pages - 1);
    char text[192];
    std::snprintf(text, sizeof(text), "%zu captured satellite records / page %zu of %zu%s",
        count, page + 1, pages, snapshot->stale ? " / stale" : "");
    surface.note(text);
    if (!snapshot->powered) surface.note("Receiver is off; no new measurements are expected");
    if (!count) surface.note("No valid GSV satellite measurements received");
    if (!snapshot->complete) surface.note("Multipart satellite report is incomplete");
    if (snapshot->truncated || snapshot->input_truncated)
        surface.note("Receiver report or bounded capture was truncated; unobserved satellites stay unknown");
    for (std::size_t i = page * 8; i < std::min(count, page * 8 + 8); ++i) {
        const auto& satellite = snapshot->satellites[i];
        char elevation[24] = "unknown", azimuth[24] = "unknown", cn0[24] = "unknown";
        if (satellite.elevation_deg)
            std::snprintf(elevation, sizeof(elevation), "%d", static_cast<int>(*satellite.elevation_deg));
        if (satellite.azimuth_deg)
            std::snprintf(azimuth, sizeof(azimuth), "%u", static_cast<unsigned>(*satellite.azimuth_deg));
        if (satellite.cn0_dbhz)
            std::snprintf(cn0, sizeof(cn0), "%u", static_cast<unsigned>(*satellite.cn0_dbhz));
        std::snprintf(text, sizeof(text), "%.2s PRN %u%s", satellite.talker.data(),
            static_cast<unsigned>(satellite.prn), satellite.stale ? " / stale" : "");
        surface.note(text);
        if (satellite.signal_id) {
            std::snprintf(text, sizeof(text), "Receiver signal ID: %u", static_cast<unsigned>(*satellite.signal_id));
            surface.note(text);
        }
        std::snprintf(text, sizeof(text), "Elevation %s deg / azimuth %s deg / C/N0 %s dB-Hz",
            elevation, azimuth, cn0);
        surface.note(text);
    }
    surface.button("Previous satellites", Kind::Previous, 0, page > 0);
    surface.button("Next satellites", Kind::Next, 0, page + 1 < pages);
    surface.note("Talker/PRN IDs are reported raw. Missing C/N0 is unknown, not zero; no constellation is guessed.");
}
}
