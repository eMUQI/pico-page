#pragma once
#include <cstdint>
struct EpdRect { int x, y, width, height; };
struct EpdWaveformPhases { int phases; const std::uint8_t* luts; const int* phase_times; };
struct EpdWaveformMode { std::uint8_t type, temp_ranges; const EpdWaveformPhases** range_data; };
struct EpdWaveformTempInterval { int min, max; };
struct EpdWaveform { std::uint8_t num_modes, num_temp_ranges; const EpdWaveformMode** mode_data; const EpdWaveformTempInterval* temp_intervals; };
struct EpdiyHighlevelState {
    std::uint8_t *front_fb, *back_fb, *difference_fb;
    bool* dirty_lines;
    std::uint8_t* dirty_columns;
};
enum EpdDrawMode { MODE_GL16 = 5, MODE_PACKING_1PPB_DIFFERENCE = 0x100 };
enum EpdDrawError { EPD_DRAW_SUCCESS, EPD_DRAW_NO_PHASES_AVAILABLE, EPD_DRAW_EMPTY_LINE_QUEUE };
inline constexpr int EPD_ROT_INVERTED_PORTRAIT = 3;
int epd_width();
int epd_height();
int epd_get_rotation();
EpdRect epd_full_screen();
void epd_difference_image_cropped(const std::uint8_t*, const std::uint8_t*, EpdRect, std::uint8_t*, bool*, std::uint8_t*);
struct EpdPhaseSpan { std::uint16_t end_column; std::uint8_t delay; };
struct EpdLinePhaseSchedule {
    unsigned frame_count;
    unsigned (*prepare_frame)(unsigned frame, void* context);
    void* context;
    const std::uint8_t* const* luts;
    unsigned lut_capacity;
    const std::int8_t* rows;
    const EpdPhaseSpan* spans;
    unsigned span_count;
};
EpdDrawError epd_draw_line_phases(const std::uint8_t*, int, const bool*, const std::uint8_t*,
                                  const EpdWaveform*, const EpdLinePhaseSchedule*);
