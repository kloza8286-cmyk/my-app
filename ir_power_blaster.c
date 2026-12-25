#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <storage/storage.h>
#include <flipper_format/flipper_format.h>
#include <infrared_worker.h>
#include <infrared_transmit.h>

#define IR_DB_PATH EXT_PATH("infrared/assets/tv.ir")

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriThread* worker_thread;
    volatile bool is_blasting;
    volatile bool should_exit;
    uint32_t signals_sent;
    FuriString* current_protocol;
} IrBlasterApp;

static void render_callback(Canvas* canvas, void* ctx) {
    IrBlasterApp* app = ctx;
    canvas_clear(canvas);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 12, AlignCenter, AlignCenter, "IR Power Blaster");

    canvas_set_font(canvas, FontSecondary);
    if(app->is_blasting) {
        canvas_draw_str_aligned(canvas, 64, 30, AlignCenter, AlignCenter, "Status: BLASTING...");
        
        char count_str[32];
        snprintf(count_str, sizeof(count_str), "Codes sent: %lu", app->signals_sent);
        canvas_draw_str_aligned(canvas, 64, 42, AlignCenter, AlignCenter, count_str);
        
        canvas_draw_str_aligned(canvas, 64, 56, AlignCenter, AlignCenter, "[OK] Stop   [Back] Exit");
    } else {
        canvas_draw_str_aligned(canvas, 64, 34, AlignCenter, AlignCenter, "Status: PAUSED");
        canvas_draw_str_aligned(canvas, 64, 56, AlignCenter, AlignCenter, "[OK] Start   [Back] Exit");
    }
}

static void input_callback(InputEvent* input_event, void* ctx) {
    IrBlasterApp* app = ctx;
    if(input_event->type == InputTypeShort) {
        furi_message_queue_put(app->event_queue, input_event, FuriWaitForever);
    }
}

static int32_t blaster_worker(void* ctx) {
    IrBlasterApp* app = ctx;
    Storage* storage = furi_record_open(RECORD_STORAGE);
    FlipperFormat* ff = flipper_format_file_alloc(storage);

    FuriString* name = furi_string_alloc();
    FuriString* type = furi_string_alloc();
    FuriString* protocol = furi_string_alloc();

    while(!app->should_exit) {
        if(!app->is_blasting) {
            furi_delay_ms(50);
            continue;
        }

        if(!flipper_format_file_open_existing(ff, IR_DB_PATH)) {
            app->is_blasting = false;
            view_port_update(app->view_port);
            furi_delay_ms(200);
            continue;
        }

        while(app->is_blasting && !app->should_exit) {
            if(!flipper_format_read_string(ff, "name", name)) {
                break;
            }

            if(furi_string_cmpi_str(name, "POWER") == 0 || furi_string_cmpi_str(name, "OFF") == 0) {
                if(flipper_format_read_string(ff, "type", type)) {
                    if(furi_string_cmp_str(type, "parsed") == 0) {
                        uint32_t address = 0;
                        uint32_t command = 0;
                        if(flipper_format_read_string(ff, "protocol", protocol) &&
                           flipper_format_read_hex(ff, "address", (uint8_t*)&address, 4) &&
                           flipper_format_read_hex(ff, "command", (uint8_t*)&command, 4)) {
                            
                            InfraredProtocol proto = infrared_get_protocol_by_name(furi_string_get_cstr(protocol));
                            if(proto != InfraredProtocolUnknown) {
                                InfraredMessage message = {
                                    .protocol = proto,
                                    .address = address,
                                    .command = command,
                                    .repeat = false,
                                };
                                infrared_send(&message, 2);
                                app->signals_sent++;
                                view_port_update(app->view_port);
                                furi_delay_ms(30);
                            }
                        }
                    } else if(furi_string_cmp_str(type, "raw") == 0) {
                        uint32_t frequency = 0;
                        float duty_cycle = 0.0f;
                        uint32_t data_count = 0;

                        if(flipper_format_read_uint32(ff, "frequency", &frequency, 1) &&
                           flipper_format_read_float(ff, "duty_cycle", &duty_cycle, 1) &&
                           flipper_format_get_value_count(ff, "data", &data_count) && data_count > 0) {
                            
                            uint32_t* timings = malloc(sizeof(uint32_t) * data_count);
                            if(flipper_format_read_uint32(ff, "data", timings, data_count)) {
                                infrared_send_raw_ext(timings, data_count, true, frequency, duty_cycle);
                                app->signals_sent++;
                                view_port_update(app->view_port);
                                furi_delay_ms(30);
                            }
                            free(timings);
                        }
                    }
                }
            }
        }

        flipper_format_file_close(ff);
    }

    furi_string_free(name);
    furi_string_free(type);
    furi_string_free(protocol);
    flipper_format_free(ff);
    furi_record_close(RECORD_STORAGE);
    return 0;
}

int32_t ir_power_blaster_app(void* p) {
    UNUSED(p);
    IrBlasterApp* app = malloc(sizeof(IrBlasterApp));
    app->is_blasting = true;
    app->should_exit = false;
    app->signals_sent = 0;
    app->current_protocol = furi_string_alloc();

    app->event_queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, render_callback, app);
    view_port_input_callback_set(app->view_port, input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    app->worker_thread = furi_thread_alloc_ex("IrBlasterWorker", 2048, blaster_worker, app);
    furi_thread_start(app->worker_thread);

    InputEvent event;
    while(!app->should_exit) {
        if(furi_message_queue_get(app->event_queue, &event, 100) == FuriStatusOk) {
            if(event.key == InputKeyOk) {
                app->is_blasting = !app->is_blasting;
                view_port_update(app->view_port);
            } else if(event.key == InputKeyBack) {
                app->is_blasting = false;
                app->should_exit = true;
            }
        }
    }

    furi_thread_join(app->worker_thread);
    furi_thread_free(app->worker_thread);

    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_GUI);
    furi_message_queue_free(app->event_queue);
    furi_string_free(app->current_protocol);
    free(app);

    return 0;
}
