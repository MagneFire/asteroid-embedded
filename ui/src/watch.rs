// Slint platform on the firmware: every screen (the watchface, the screens beside it and the
// overlay) is its own Slint window rendered into its own persistent premultiplied RGBA layer, only
// where it changed and on the GPU while it is on; the caller places and composites the layers on
// the GPU. All screens get the same state through their Face global. On Cortex-M there is one
// window, showing the screen on the display with the overlay over it, drawn line by line straight
// to the panel where it changed; switching screens rebuilds it.
#[cfg(not(feature = "mcu"))]
use crate::packed::{Packed, packed_font};
#[cfg(not(feature = "mcu"))]
use crate::paint::{self, GpuLayer};
use alloc::boxed::Box;
use alloc::collections::VecDeque;
use alloc::rc::Rc;
use alloc::vec::Vec;
use core::cell::{Cell, RefCell, UnsafeCell};
use core::time::Duration;
#[cfg(not(feature = "mcu"))]
use slint::platform::software_renderer::PremultipliedRgbaColor;
use slint::platform::software_renderer::{MinimalSoftwareWindow, RepaintBufferType};
use slint::platform::{Platform, PointerEventButton, WindowAdapter, WindowEvent};
use slint::{ComponentHandle, Model, PhysicalPosition, PhysicalSize, PlatformError, VecModel};

slint::include_modules!();

unsafe extern "C" {
    fn time_ms() -> u32;
    #[cfg(not(feature = "mcu"))]
    fn dcache_clean_invalidate_range(addr: *const u8, size: u32);
}

#[cfg(not(feature = "mcu"))]
const SCREENS: usize = 7;
#[cfg(feature = "mcu")]
const SCREENS: usize = 1;
const NOTES: usize = 1;
const TODAY: usize = 2;
const LAUNCHER: usize = 3;
const OVERLAY: usize = 4;
const QUICK: usize = 5;
const APP: usize = 6;
/// The apps the firmware treats apart, as apps.slint numbers them.
const HEART_APP: i32 = 6;
#[cfg(feature = "mcu")]
const ACTIVITY_APP: i32 = 11;
#[cfg(feature = "mcu")]
const STEPS_APP: i32 = 12;
const COMPASS_APP: i32 = 13;

struct Static<T>(UnsafeCell<T>);
unsafe impl<T> Sync for Static<T> {}

static WINDOWS: Static<RefCell<Vec<Rc<MinimalSoftwareWindow>>>> =
    Static(UnsafeCell::new(RefCell::new(Vec::new())));
static UI: Static<Option<Ui>> = Static(UnsafeCell::new(None));

/// The fonts text is drawn with, scaled to whatever size it asks for, registered in the font
/// context all windows share before any text is laid out.
#[cfg(not(feature = "mcu"))]
pub(crate) static FONTS: [Packed; 4] = [
    packed_font!("NotoSans[wdth,wght].ttf"),
    packed_font!("Roboto-Medium.ttf"),
    packed_font!("Roboto-Light.ttf"),
    packed_font!("AsteroidDate-Light.ttf"),
];

struct Firmware {
    last_ms: Cell<u32>,
    elapsed_ms: Cell<u64>,
}

impl Platform for Firmware {
    fn create_window_adapter(&self) -> Result<Rc<dyn WindowAdapter>, PlatformError> {
        let window = MinimalSoftwareWindow::new(RepaintBufferType::ReusedBuffer);
        unsafe { &*WINDOWS.0.get() }
            .borrow_mut()
            .push(window.clone());
        Ok(window)
    }

    fn duration_since_start(&self) -> Duration {
        let now = unsafe { time_ms() };
        let elapsed = self.elapsed_ms.get() + now.wrapping_sub(self.last_ms.get()) as u64;
        self.last_ms.set(now);
        self.elapsed_ms.set(elapsed);
        Duration::from_millis(elapsed)
    }
}

struct Panel {
    window: Rc<MinimalSoftwareWindow>,
    #[cfg(not(feature = "mcu"))]
    layer: &'static mut [PremultipliedRgbaColor],
}

type Queue = Rc<RefCell<Vec<i32>>>;

/// The types shared with C, laid out as ui.h declares them.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiAlarm {
    hour: u8,
    minute: u8,
    days: u8,
    on: bool,
}

/// A tile of the Diamonds game, as the firmware keeps it.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiTile {
    x: i8,
    y: i8,
    val: u16,
    pop: bool,
    anim: bool,
}

/// An event of the Agenda app: its index in the agenda, start and end in minutes of the day, and
/// its title, NUL-terminated.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct UiAgenda {
    index: i16,
    start: u16,
    end: u16,
    title: [u8; 24],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiRgb {
    r: u8,
    g: u8,
    b: u8,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiColors {
    center: UiRgb,
    outer: UiRgb,
}

/// The quick panel's toggles that can be hidden, as UI_QUICK_TOGGLES.
const QUICK_TOGGLES: i32 = 7;
const QUICK_CINEMA: i32 = 3;

/// The settings as the firmware keeps them: brightnesses in per cent, the nightstand delay in
/// seconds, burn_in 0 off, 1 high, 2 medium, 3 low, tilt 0 off, 1 wakes the screen, 2 shows the
/// always-on face, 3 lights the screen behind the hub's display or the hands; tilt_light_color 0
/// auto, 1 white, 2 red.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiSettings {
    brightness: u8,
    nightstand_brightness: u8,
    nightstand_delay: u8,
    burn_in: u8,
    bluetooth: bool,
    vibration: bool,
    aod: bool,
    clock12: bool,
    tilt: u8,
    tap: bool,
    fahrenheit: bool,
    nightstand_aod: bool,
    nightstand_rotate: bool,
    auto_brightness: bool,
    height_cm: u8,
    weight_kg: u8,
    hr_interval: u8,
    age: u8,
    male: bool,
    tilt_light_color: u8,
    off_wrist: bool,
    quick_hidden: u8,
    quick_anim: bool,
    cinema: bool,
}

/// What the watch has: profile is a hub that works out the distance and calories from the wearer's
/// age and sex as well, passive one that logs the heart rate by itself.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiBoard {
    heart_rate: bool,
    round: bool,
    light_sensor: bool,
    burn_in: bool,
    profile: bool,
    passive: bool,
}

/// The watchface, whether nightstand mode is on in the settings and whether it is in effect.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiFace {
    watchface: i32,
    nightstand_setting: bool,
    nightstand: bool,
}

/// Something the user did, for the firmware to act on: kind is one of the EVENT_* values, value
/// the setting, action, app, notification or alarm index it is about, and alarm the alarm as
/// edited, or for a snoozed notification how long in its hour and minute.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct UiEvent {
    kind: u32,
    value: i32,
    arg: i32,
    alarm: UiAlarm,
}

mod codes {
    #![allow(dead_code)]
    include!(concat!(env!("OUT_DIR"), "/codes.rs"));
}
use codes::*;

const _: () =
    assert!(core::mem::size_of::<UiAlarm>() == 4 && core::mem::size_of::<UiColors>() == 6);
const _: () =
    assert!(core::mem::size_of::<UiTile>() == 6 && core::mem::size_of::<UiAgenda>() == 30);
const _: () =
    assert!(core::mem::size_of::<UiEvent>() == 16 && core::mem::size_of::<UiSettings>() == 24);
const _: () = assert!(core::mem::size_of::<UiBoard>() == 6 && core::mem::size_of::<UiFace>() == 8);

type Events = Rc<RefCell<VecDeque<UiEvent>>>;

fn event(events: &Events, kind: u32, value: i32) {
    events.borrow_mut().push_back(UiEvent {
        kind,
        value,
        arg: 0,
        alarm: UiAlarm::default(),
    });
}

fn rgb(c: slint::Color) -> UiRgb {
    UiRgb {
        r: c.red(),
        g: c.green(),
        b: c.blue(),
    }
}

/// A turn of the crown not yet scrolled: its steps so far and the crown-turn they went out as.
#[derive(Clone, Copy)]
struct Turn {
    panel: u32,
    x: i32,
    y: i32,
    dy: i32,
    steps: i32,
    turn: i32,
}

struct Ui {
    screens: Vec<Screen>,
    panels: Vec<Panel>,
    /// The screen the window shows (Cortex-M).
    #[cfg(feature = "mcu")]
    shown: usize,
    #[cfg(feature = "mcu")]
    line: Vec<slint::platform::software_renderer::Rgb565Pixel>,
    notes: Rc<VecModel<Note>>,
    forecast: Rc<VecModel<Day>>,
    alarms: Rc<VecModel<AlarmItem>>,
    tiles: Rc<VecModel<Tile>>,
    agenda: Rc<VecModel<AgendaItem>>,
    today: Rc<VecModel<AgendaItem>>,
    opened: Queue,
    events: Events,
    turn: Option<Turn>,
    #[cfg(not(feature = "mcu"))]
    stride: usize,
    #[cfg(not(feature = "mcu"))]
    width: usize,
    #[cfg(not(feature = "mcu"))]
    height: usize,
}

impl Ui {
    /// The screen that shows panel.
    #[cfg(not(feature = "mcu"))]
    fn screen(&self, panel: usize) -> &Screen {
        &self.screens[panel]
    }

    #[cfg(feature = "mcu")]
    fn screen(&self, _panel: usize) -> &Screen {
        &self.screens[0]
    }
}

static BUSY: Static<Cell<bool>> = Static(UnsafeCell::new(Cell::new(false)));

/// The UI, for the length of f, to one caller at a time: the ui_* functions run from the main
/// loop only, and one that called another while holding the UI would hand out a second &mut to
/// it, so that is a panic (a fault record) instead.
fn with_ui<R>(f: impl FnOnce(&mut Ui) -> R) -> Option<R> {
    let busy = unsafe { &*BUSY.0.get() };
    assert!(!busy.replace(true), "ui re-entered");
    let r = unsafe { (*UI.0.get()).as_mut() }.map(f);
    busy.set(false);
    r
}

fn each(f: impl Fn(Face)) {
    with_ui(|ui| {
        for screen in &ui.screens {
            f(screen.global::<Face>());
        }
    });
}

fn pop(queue: &Queue) -> Option<i32> {
    let mut queue = queue.borrow_mut();
    if queue.is_empty() {
        None
    } else {
        Some(queue.remove(0))
    }
}

#[cfg(not(feature = "mcu"))]
fn open(
    component: &impl ComponentHandle,
    layer: *mut u32,
    stride: usize,
    width: usize,
    height: usize,
) -> Option<Panel> {
    let window = unsafe { &*WINDOWS.0.get() }.borrow_mut().pop()?;
    window.set_size(PhysicalSize::new(width as u32, height as u32));
    component.show().ok()?;
    let layer = unsafe {
        core::slice::from_raw_parts_mut(layer as *mut PremultipliedRgbaColor, stride * height)
    };
    layer.fill(PremultipliedRgbaColor::default());
    unsafe { dcache_clean_invalidate_range(layer.as_ptr() as *const u8, (layer.len() * 4) as u32) };
    window.request_redraw();
    Some(Panel { window, layer })
}

#[cfg(feature = "mcu")]
fn open(component: &impl ComponentHandle, width: usize, height: usize) -> Option<Panel> {
    let window = unsafe { &*WINDOWS.0.get() }.borrow_mut().pop()?;
    window.set_size(PhysicalSize::new(width as u32, height as u32));
    crate::fonts::register(&window);
    component.show().ok()?;
    window.request_redraw();
    Some(Panel { window })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_init(
    heap: *mut u8,
    heap_size: u32,
    layers: *mut u32,
    panel_px: u32,
    stride_px: u32,
    width: u32,
    height: u32,
) -> bool {
    #[cfg(not(feature = "mcu"))]
    let bad = layers.is_null()
        || width == 0
        || height == 0
        || stride_px < width
        || panel_px < stride_px * height;
    #[cfg(feature = "mcu")]
    let bad = {
        let _ = (layers, panel_px);
        width == 0 || height == 0
    };
    if with_ui(|_| ()).is_some() || heap.is_null() || heap_size == 0 || bad {
        return false;
    }
    unsafe { crate::heap_init(heap, heap_size as usize) };
    let platform = Firmware {
        last_ms: Cell::new(unsafe { time_ms() }),
        elapsed_ms: Cell::new(0),
    };
    if slint::platform::set_platform(Box::new(platform)).is_err() {
        return false;
    }
    #[cfg(not(feature = "mcu"))]
    {
        let fonts = i_slint_core::context::with_global_context(
            || Err(PlatformError::NoPlatform),
            |ctx| {
                let mut fonts = ctx.font_context().borrow_mut();
                FONTS
                    .iter()
                    .for_each(|font| fonts.register_static_font(font.inflate()));
                #[cfg(feature = "fallback-fonts")]
                {
                    crate::fallback::chain(&mut fonts.collection);
                    fonts.load_fonts = Some(crate::fallback::load);
                }
            },
        );
        if fonts.is_err() {
            return false;
        }
        crate::icons::init();
    }
    #[cfg_attr(feature = "mcu", allow(unused_variables))]
    let (stride, width, height) = (stride_px as usize, width as usize, height as usize);
    let notes = Rc::new(VecModel::default());
    let forecast = Rc::new(VecModel::default());
    let alarms = Rc::new(VecModel::default());
    let tiles = Rc::new(VecModel::from(
        alloc::vec![Tile { x: -1, y: -1, val: 0, pop: false, anim: false }; 16],
    ));
    let agenda = Rc::new(VecModel::default());
    let today = Rc::new(VecModel::default());
    let (opened, events): (Queue, Events) = Default::default();
    let mut screens = Vec::new();
    let mut panels = Vec::new();
    for kind in 0..SCREENS {
        let Ok(screen) = Screen::new() else {
            return false;
        };
        screen.set_kind(kind as i32);
        screen
            .global::<Icons>()
            .on_get(|name, w, h| crate::icons::icon(&name, w, h));
        screen.global::<Theme>().set_width(width as f32);
        screen.global::<Theme>().set_height(height as f32);
        #[cfg(not(feature = "mcu"))]
        {
            let icons = screen.global::<Icons>();
            icons.on_arc_box(crate::arc_pieces::bounding_box);
            icons.on_arc(crate::arc_pieces::draw);
        }
        #[cfg(feature = "mcu")]
        screen.set_overlay(true);
        let face = screen.global::<Face>();
        face.set_notes(notes.clone().into());
        face.set_weather_forecast(forecast.clone().into());
        face.set_alarms(alarms.clone().into());
        face.set_game_tiles(tiles.clone().into());
        face.set_agenda(agenda.clone().into());
        face.set_agenda_today(today.clone().into());
        let queue = events.clone();
        face.on_alarm_saved(move |index, hour, minute, days, on| {
            let alarm = UiAlarm {
                hour: hour as u8,
                minute: minute as u8,
                days: days as u8,
                on,
            };
            queue.borrow_mut().push_back(UiEvent {
                kind: UI_EVENT_ALARM_EDIT,
                value: index,
                arg: 0,
                alarm,
            });
        });
        let queue = events.clone();
        face.on_alarm_deleted(move |index| event(&queue, UI_EVENT_ALARM_DELETE, index));
        let queue = events.clone();
        face.on_alarm_action(move |action| event(&queue, UI_EVENT_ALARM_RING, action));
        let queue = events.clone();
        face.on_clock_action(move |action| event(&queue, UI_EVENT_CLOCK, action));
        let queue = opened.clone();
        face.on_notification_opened(move |id| queue.borrow_mut().push(id));
        let queue = events.clone();
        face.on_notification_dismissed(move |id| event(&queue, UI_EVENT_DISMISS, id));
        let queue = events.clone();
        face.on_notifications_cleared(move || event(&queue, UI_EVENT_DISMISS_ALL, 0));
        let queue = events.clone();
        face.on_notification_snoozed(move |id, minutes| {
            let alarm = UiAlarm {
                hour: (minutes / 60) as u8,
                minute: (minutes % 60) as u8,
                ..Default::default()
            };
            queue.borrow_mut().push_back(UiEvent {
                kind: UI_EVENT_SNOOZE,
                value: id,
                arg: 0,
                alarm,
            });
        });
        let queue = events.clone();
        face.on_media_action(move |action| event(&queue, UI_EVENT_MEDIA, action));
        let queue = events.clone();
        face.on_crown_ticked(move || event(&queue, UI_EVENT_CROWN_TICK, 0));
        let queue = events.clone();
        face.on_app_opened(move |app| event(&queue, UI_EVENT_APP, app));
        let queue = events.clone();
        face.on_setting_toggled(move |setting| event(&queue, UI_EVENT_SETTING, setting));
        let queue = events.clone();
        face.on_timer_set(move |seconds| event(&queue, UI_EVENT_TIMER_SET, seconds));
        let queue = events.clone();
        face.on_brightness_set(move |percent| event(&queue, UI_EVENT_BRIGHTNESS, percent));
        let queue = events.clone();
        face.on_setting_set(move |setting, value| {
            queue.borrow_mut().push_back(UiEvent {
                kind: UI_EVENT_SETTING_VALUE,
                value: setting,
                arg: value,
                alarm: UiAlarm::default(),
            })
        });
        let queue = events.clone();
        face.on_time_set(move |minutes| event(&queue, UI_EVENT_TIME_SET, minutes));
        let queue = events.clone();
        face.on_calc_key(move |key| event(&queue, UI_EVENT_CALC, key));
        let queue = events.clone();
        face.on_game_move(move |dir| event(&queue, UI_EVENT_GAME, dir));
        let queue = events.clone();
        face.on_agenda_day(move |day, month, year| {
            event(
                &queue,
                UI_EVENT_AGENDA_DAY,
                (year - 2000) << 9 | month << 5 | day,
            )
        });
        let queue = events.clone();
        face.on_agenda_saved(move |index, day, month, year, start, end| {
            let date = (year - 2000) << 9 | month << 5 | day;
            let value = date << 8 | (index & 0xff);
            queue.borrow_mut().push_back(UiEvent {
                kind: UI_EVENT_AGENDA_EDIT,
                value,
                arg: start << 16 | end,
                alarm: UiAlarm::default(),
            });
        });
        let queue = events.clone();
        face.on_agenda_deleted(move |index| event(&queue, UI_EVENT_AGENDA_DELETE, index));
        let queue = events.clone();
        face.on_workout(move |start| event(&queue, UI_EVENT_WORKOUT, start as i32));
        let queue = events.clone();
        face.on_date_set(move |day, month, year| {
            event(
                &queue,
                UI_EVENT_DATE_SET,
                (year - 2000) << 9 | month << 5 | day,
            )
        });
        #[cfg(not(feature = "mcu"))]
        let Some(panel) = open(
            &screen,
            unsafe { layers.add(kind * panel_px as usize) },
            stride,
            width,
            height,
        ) else {
            return false;
        };
        #[cfg(feature = "mcu")]
        let Some(panel) = open(&screen, width, height) else {
            return false;
        };
        #[cfg(feature = "mcu")]
        {
            let window = panel.window.clone();
            face.on_battery_ring(move |shown, color, dx, dy| {
                let (size, k) = (window.size(), window.window().scale_factor());
                crate::ring::set(
                    shown,
                    color,
                    dx * k,
                    dy * k,
                    size.width,
                    size.height,
                    |x, y, w, h| mark_dirty(&window, x, y, w, h),
                );
            });
        }
        #[cfg(feature = "mcu")]
        if BUILD_HEART {
            let window = panel.window.clone();
            face.on_heart_arc(move |start, first_end, gap_end, end, arrow| {
                let size = window.size();
                crate::arc::set(
                    crate::arc::Arc {
                        start,
                        first_end,
                        gap_end,
                        end,
                        arrow,
                        ..Default::default()
                    },
                    size.width,
                    size.height,
                    |x, y, w, h| mark_dirty(&window, x, y, w, h),
                );
            });
        }
        #[cfg(feature = "mcu")]
        if BUILD_ACTIVITY || (BUILD_STEPS && !BUILD_LAUNCHER) {
            let window = panel.window.clone();
            face.on_steps_ring(move |end, dx| {
                let size = window.size();
                let ring = crate::arc::Arc {
                    start: 115,
                    first_end: end,
                    steps: true,
                    dx: dx * window.window().scale_factor(),
                    ..Default::default()
                };
                crate::arc::set(ring, size.width, size.height, |x, y, w, h| {
                    mark_dirty(&window, x, y, w, h)
                });
            });
        }
        screens.push(screen);
        panels.push(panel);
    }
    #[cfg(not(feature = "mcu"))]
    let ui = Ui {
        screens,
        panels,
        notes,
        forecast,
        alarms,
        tiles,
        agenda,
        today,
        opened,
        events,
        turn: None,
        stride,
        width,
        height,
    };
    #[cfg(feature = "mcu")]
    let ui = Ui {
        screens,
        panels,
        shown: 0,
        line: alloc::vec![Default::default(); width],
        notes,
        forecast,
        alarms,
        tiles,
        agenda,
        today,
        opened,
        events,
        turn: None,
    };
    unsafe { *UI.0.get() = Some(ui) };
    true
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_clock(
    hour: u32,
    minute: u32,
    second: u32,
    weekday: u32,
    day: u32,
    month: u32,
    year: u32,
    rtc: u32,
) {
    each(|face| {
        face.set_now(rtc as i32);
        face.set_hour(hour.min(23) as i32);
        face.set_minute(minute.min(59) as i32);
        face.set_second(second.min(59) as i32);
        face.set_weekday(weekday.min(6) as i32);
        face.set_day(day.clamp(1, 31) as i32);
        face.set_month(month.clamp(1, 12) as i32);
        face.set_year(year.clamp(2000, 2099) as i32);
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_board(name: *const u8, len: u32, board: *const UiBoard) {
    if board.is_null() {
        return;
    }
    let board = unsafe { *board };
    let name = unsafe { text(name, len) };
    each(|face| {
        face.set_board(name.clone());
        face.set_has_heart_rate(board.heart_rate);
        face.set_round_screen(board.round);
        face.set_has_light_sensor(board.light_sensor);
        face.set_has_burn_in(board.burn_in);
        face.set_has_profile(board.profile);
        face.set_has_passive(board.passive);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_timepiece(on: bool) {
    each(|face| face.set_has_timepiece(on));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_ap_off(off: bool) {
    each(|face| face.set_ap_off(off));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_hands(on: bool) {
    each(|face| face.set_has_hands(on));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_restart_hold(stage: i32) {
    each(|face| face.set_restart_hold(stage));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_tilt_light(on: bool) {
    each(|face| face.set_has_tilt_light(on));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_magnetometer(on: bool) {
    each(|face| face.set_has_compass(on));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_barometer(on: bool) {
    each(|face| face.set_has_barometer(on));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_chin(px: u32) {
    with_ui(|ui| {
        for screen in &ui.screens {
            screen
                .global::<Face>()
                .set_chin(px as f32 / screen.window().scale_factor());
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_connected(connected: bool) {
    each(|face| face.set_bluetooth_connected(connected));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_bonded(bonded: bool) {
    each(|face| face.set_bluetooth_bonded(bonded));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_heart_rate(bpm: u32) {
    each(|face| face.set_heart_rate(bpm as i32));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_heading(degrees: u32, state: u32) {
    each(|face| {
        face.set_heading(degrees.min(359) as i32);
        face.set_compass_state(state as i32);
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_activity(
    today: u32,
    goal: u32,
    distance_m: u32,
    kcal: u32,
    floors: u32,
    days: *const u32,
    n: u32,
) {
    let days = if days.is_null() {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(days, n as usize) }
    };
    let days: Vec<i32> = days.iter().map(|&d| d as i32).collect();
    with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        face.set_activity_today(today as i32);
        face.set_activity_goal(goal as i32);
        face.set_activity_distance(distance_m as i32);
        face.set_activity_kcal(kcal as i32);
        face.set_activity_floors(floors as i32);
        face.set_activity_days(Rc::new(VecModel::from(days)).into());
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_workout(
    running: bool,
    start: u32,
    seconds: u32,
    steps: u32,
    distance_m: u32,
    kcal: u32,
    avg_bpm: u32,
    max_bpm: u32,
) {
    with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        face.set_workout_running(running);
        face.set_workout_start(start as i32);
        face.set_workout_seconds(seconds as i32);
        face.set_workout_steps(steps as i32);
        face.set_workout_distance(distance_m as i32);
        face.set_workout_kcal(kcal as i32);
        face.set_workout_avg_bpm(avg_bpm as i32);
        face.set_workout_max_bpm(max_bpm as i32);
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_heart_log(x: *const u16, bpm: *const u8, n: u32) {
    let (x, bpm) = if x.is_null() || bpm.is_null() {
        (&[][..], &[][..])
    } else {
        unsafe {
            (
                core::slice::from_raw_parts(x, n as usize),
                core::slice::from_raw_parts(bpm, n as usize),
            )
        }
    };
    let points: Vec<HeartPoint> = x
        .iter()
        .zip(bpm)
        .map(|(&x, &b)| HeartPoint {
            x: x as i32,
            bpm: b as i32,
        })
        .collect();
    with_ui(|ui| {
        ui.screen(APP)
            .global::<Face>()
            .set_heart_log(Rc::new(VecModel::from(points)).into())
    });
}

/// The app on the app panel, -1 for none.
#[unsafe(no_mangle)]
pub extern "C" fn ui_get_open_app() -> i32 {
    with_ui(|ui| ui.screen(APP).global::<Face>().get_app()).unwrap_or(-1)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_calc(shown: *const u8, shown_len: u32, length: u32) {
    let shown = unsafe { text(shown, shown_len) };
    with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        face.set_calc_shown(shown);
        face.set_calc_length(length as i32);
    });
}

/// The Diamonds game's UI_TILES tiles, changed in place so the UI animates their moves.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_game(tiles: *const UiTile, score: u32, best: u32, over: bool) {
    if tiles.is_null() {
        return;
    }
    let tiles = unsafe { core::slice::from_raw_parts(tiles, 16) };
    with_ui(|ui| {
        for (i, t) in tiles.iter().enumerate() {
            let tile = Tile {
                x: t.x as i32,
                y: t.y as i32,
                val: t.val as i32,
                pop: t.pop,
                anim: t.anim,
            };
            if ui.tiles.row_data(i) != Some(tile.clone()) {
                ui.tiles.set_row_data(i, tile);
            }
        }
        let face = ui.screen(APP).global::<Face>();
        face.set_game_score(score as i32);
        face.set_game_best(best as i32);
        face.set_game_over(over);
    });
}

fn agenda_items(events: *const UiAgenda, n: u32) -> Vec<AgendaItem> {
    let events = if events.is_null() {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(events, n as usize) }
    };
    events
        .iter()
        .map(|e| {
            let len = e
                .title
                .iter()
                .position(|&b| b == 0)
                .unwrap_or(e.title.len());
            AgendaItem {
                index: e.index as i32,
                start: e.start as i32,
                end: e.end as i32,
                title: unsafe { text(e.title.as_ptr(), len as u32) },
            }
        })
        .collect()
}

/// The events of the day the Agenda app shows.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_agenda(events: *const UiAgenda, n: u32) {
    let items = agenda_items(events, n);
    with_ui(|ui| ui.agenda.set_vec(items));
}

/// Today's events, for Today.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_today(events: *const UiAgenda, n: u32) {
    let items = agenda_items(events, n);
    with_ui(|ui| ui.today.set_vec(items));
}

/// Whether the Flashlight app has its light on.
#[unsafe(no_mangle)]
pub extern "C" fn ui_is_flashlight_on() -> bool {
    with_ui(|ui| ui.screen(APP).global::<Face>().get_flashlight_on()).unwrap_or(false)
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_battery(percent: u32, charging: bool) {
    each(|face| {
        face.set_battery_percent(percent.min(100) as i32);
        face.set_charging(charging);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_ambient(ambient: bool) {
    each(|face| face.set_ambient(ambient));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_slept() {
    each(|face| face.set_sleeps(face.get_sleeps().wrapping_add(1)));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_passkey(passkey: i32) {
    each(|face| face.set_passkey(passkey));
}

unsafe fn text(p: *const u8, len: u32) -> slint::SharedString {
    if p.is_null() {
        return slint::SharedString::new();
    }
    let bytes = unsafe { core::slice::from_raw_parts(p, len as usize) };
    let s = match core::str::from_utf8(bytes) {
        Ok(s) => s,
        Err(e) => core::str::from_utf8(&bytes[..e.valid_up_to()]).unwrap_or(""),
    };
    #[cfg(feature = "mcu")]
    if let Some(folded) = crate::fonts::fold(s) {
        return folded.into();
    }
    s.into()
}

fn note_icon(name: &str) -> slint::SharedString {
    if crate::icons::exists(name) {
        name.into()
    } else {
        slint::SharedString::new()
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_clear_notifications() {
    with_ui(|ui| ui.notes.set_vec(Vec::new()));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_insert_notification(
    row: u32,
    id: i32,
    app: *const u8,
    app_len: u32,
    summary: *const u8,
    summary_len: u32,
    body: *const u8,
    body_len: u32,
    icon: *const u8,
    icon_len: u32,
    time: u32,
) {
    let note = Note {
        id,
        icon: note_icon(unsafe { text(icon, icon_len) }.as_str()),
        app: unsafe { text(app, app_len) },
        summary: unsafe { text(summary, summary_len) },
        body: unsafe { text(body, body_len) },
        time: time as i32,
    };
    with_ui(|ui| {
        let row = (row as usize).min(ui.notes.row_count());
        ui.notes.insert(row, note);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_remove_notification(row: u32) {
    with_ui(|ui| {
        if (row as usize) < ui.notes.row_count() {
            ui.notes.remove(row as usize);
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_show_notification(id: i32) {
    let Some(note) = with_ui(|ui| ui.notes.iter().find(|n| n.id == id)).flatten() else {
        return;
    };
    each(|face| {
        face.set_notification_id(note.id);
        face.set_notification_icon(note.icon.clone());
        face.set_notification_app(note.app.clone());
        face.set_notification_summary(note.summary.clone());
        face.set_notification_body(note.body.clone());
        face.set_notification_shown(true);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_hide_notification() {
    each(|face| face.set_notification_shown(false));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_show_low_battery() {
    each(|face| face.set_low_battery(true));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_hide_low_battery() {
    each(|face| face.set_low_battery(false));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_dismiss_popup() {
    each(|face| {
        if face.get_notification_shown() {
            face.set_notification_shown(false);
        } else {
            face.set_low_battery(false);
        }
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_media(
    title: *const u8,
    title_len: u32,
    artist: *const u8,
    artist_len: u32,
    album: *const u8,
    album_len: u32,
    playing: bool,
    volume: i32,
) {
    let (title, artist, album) = unsafe {
        (
            text(title, title_len),
            text(artist, artist_len),
            text(album, album_len),
        )
    };
    each(|face| {
        face.set_media_title(title.clone());
        face.set_media_artist(artist.clone());
        face.set_media_album(album.clone());
        face.set_media_playing(playing);
        face.set_media_volume(volume.clamp(-1, 100));
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_launcher(layout: i32) {
    each(|face| face.set_launcher(layout));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_get_notes_edges() -> u32 {
    with_ui(|ui| ui.screen(NOTES).global::<Face>().get_notes_edges() as u32).unwrap_or(2 | 16)
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_get_launcher_edges() -> u32 {
    with_ui(|ui| ui.screen(LAUNCHER).global::<Face>().get_launcher_edges() as u32).unwrap_or(4)
}

/// Where the launcher is, in apps.
#[unsafe(no_mangle)]
pub extern "C" fn ui_get_launcher_position() -> f32 {
    with_ui(|ui| ui.screen(LAUNCHER).global::<Face>().get_launcher_position()).unwrap_or(0.0)
}

mod parts {
    #![allow(dead_code)]
    include!(concat!(env!("OUT_DIR"), "/parts.rs"));
}
use parts::*;

/// Whether the build has panel's screen.
#[unsafe(no_mangle)]
pub extern "C" fn ui_has_panel(panel: u32) -> bool {
    match panel as usize {
        NOTES => BUILD_NOTES,
        TODAY => BUILD_TODAY,
        LAUNCHER => BUILD_LAUNCHER,
        QUICK => BUILD_QUICK,
        p => p <= APP,
    }
}

/// Whether the build has app.
#[unsafe(no_mangle)]
pub extern "C" fn ui_has_app(app: i32) -> bool {
    const APPS: [bool; 14] = [
        BUILD_MUSIC,
        BUILD_SETTINGS,
        BUILD_ALARM,
        BUILD_TIMER,
        BUILD_STOPWATCH,
        BUILD_WEATHER,
        BUILD_HEART,
        BUILD_FLASHLIGHT,
        BUILD_CALCULATOR,
        BUILD_DIAMONDS,
        BUILD_AGENDA,
        BUILD_ACTIVITY,
        BUILD_STEPS && !BUILD_LAUNCHER,
        BUILD_COMPASS,
    ];
    usize::try_from(app)
        .ok()
        .and_then(|a| APPS.get(a))
        .copied()
        .unwrap_or(false)
}

/// Whether the build has watchface: the digital one, or the classic one.
#[unsafe(no_mangle)]
pub extern "C" fn ui_has_face(watchface: i32) -> bool {
    watchface == 0 || (watchface == 1 && BUILD_CLASSIC)
}

/// Whether the build has the launcher layout, numbered as the Launcher setting numbers them.
#[unsafe(no_mangle)]
pub extern "C" fn ui_has_layout(layout: i32) -> bool {
    const LAYOUTS: [bool; 7] = [
        BUILD_LAUNCHER,
        BUILD_LAUNCHER,
        BUILD_THREE_ICONS,
        BUILD_TWO_COLUMNS,
        BUILD_TURBO_LIST,
        BUILD_THREE_BY_THREE,
        BUILD_SPEED_DIAL,
    ];
    usize::try_from(layout)
        .ok()
        .and_then(|l| LAYOUTS.get(l))
        .copied()
        .unwrap_or(false)
}

/// Which panel the stack has on screen, under any app.
#[unsafe(no_mangle)]
pub extern "C" fn ui_set_screen(panel: u32) {
    each(|face| face.set_screen(panel as i32));
}

/// Shows panel in the window, rebuilding it for another screen; the overlay is in every one.
#[cfg(feature = "mcu")]
fn show(ui: &mut Ui, panel: usize) {
    if panel == ui.shown || panel == OVERLAY || panel > APP {
        return;
    }
    ui.shown = panel;
    // The screen on show goes before the next one is made: the heap may not have room for both.
    ui.screens[0].set_kind(-1);
    i_slint_core::window::WindowInner::from_pub(ui.panels[0].window.window())
        .ensure_tree_instantiated();
    ui.screens[0].set_kind(panel as i32);
    ui.panels[0].window.request_redraw();
}

/// The mesh colours of the launcher page on screen, blended between the two pages it is between;
/// false for the layouts that keep the mesh grey.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_get_launcher_colors(out: *mut UiColors) -> bool {
    with_ui(|ui| {
        let screen = &ui.screen(LAUNCHER);
        let apps = screen.global::<Apps>().get_list();
        let n = apps.row_count();
        let layout = screen.global::<Face>().get_launcher();
        if n == 0 || out.is_null() || layout == 4 || layout == 5 {
            return false;
        }
        // The speed dial wraps, from the last app back to the first.
        let wrap = layout == 6;
        let pos = screen
            .global::<Face>()
            .get_launcher_position()
            .clamp(0.0, if wrap { n } else { n - 1 } as f32);
        let (i, t) = (pos as usize % n, pos - (pos as usize) as f32);
        let a = apps.row_data(i).unwrap();
        let b = apps
            .row_data(if wrap {
                (i + 1) % n
            } else {
                (i + 1).min(n - 1)
            })
            .unwrap();
        let mix = |x: slint::Color, y: slint::Color| {
            let c = |p: u8, q: u8| (p as f32 * (1.0 - t) + q as f32 * t) as u8;
            UiRgb {
                r: c(x.red(), y.red()),
                g: c(x.green(), y.green()),
                b: c(x.blue(), y.blue()),
            }
        };
        unsafe {
            *out = UiColors {
                center: mix(a.center, b.center),
                outer: mix(a.outer, b.outer),
            }
        };
        true
    })
    .unwrap_or(false)
}

/// The background colours of an app; false for an unknown app.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_get_app_colors(app: i32, out: *mut UiColors) -> bool {
    with_ui(|ui| {
        let apps = ui.screen(LAUNCHER).global::<Apps>().get_list();
        let Some(a) = apps.iter().find(|a| a.id == app) else {
            return false;
        };
        if out.is_null() {
            return false;
        }
        unsafe {
            *out = UiColors {
                center: rgb(a.center),
                outer: rgb(a.outer),
            }
        };
        true
    })
    .unwrap_or(false)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_settings(settings: *const UiSettings) {
    if settings.is_null() {
        return;
    }
    let s = unsafe { *settings };
    each(|face| {
        face.set_brightness(s.brightness.min(100) as i32);
        face.set_bluetooth_on(s.bluetooth);
        face.set_vibration_on(s.vibration);
        face.set_aod_on(s.aod);
        face.set_cinema_on(s.cinema);
        face.set_clock12(s.clock12);
        face.set_tilt(s.tilt as i32);
        face.set_tap_on(s.tap);
        face.set_fahrenheit(s.fahrenheit);
        face.set_nightstand_brightness(s.nightstand_brightness as i32);
        face.set_nightstand_delay(s.nightstand_delay as i32);
        face.set_nightstand_aod(s.nightstand_aod);
        face.set_nightstand_rotate(s.nightstand_rotate);
        face.set_burn_in(s.burn_in as i32);
        face.set_auto_brightness(s.auto_brightness);
        face.set_height_cm(s.height_cm as i32);
        face.set_weight_kg(s.weight_kg as i32);
        face.set_hr_interval(s.hr_interval as i32);
        face.set_age(s.age as i32);
        face.set_male(s.male);
        face.set_tilt_light_color(s.tilt_light_color as i32);
        face.set_off_wrist_on(s.off_wrist);
        face.set_quick_anim(s.quick_anim);
        let on: Vec<bool> = (0..QUICK_TOGGLES)
            .map(|i| s.quick_hidden >> i & 1 == 0)
            .collect();
        let shown: Vec<i32> = (0..QUICK_TOGGLES)
            .filter(|&i| on[i as usize] || s.cinema && i == QUICK_CINEMA)
            .collect();
        face.set_quick_on(Rc::new(VecModel::from(on)).into());
        face.set_quick_shown(Rc::new(VecModel::from(shown)).into());
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_build(build: *const u8) {
    let len = if build.is_null() {
        0
    } else {
        unsafe { core::ffi::CStr::from_ptr(build as *const core::ffi::c_char) }.count_bytes()
    };
    let build = unsafe { text(build, len as u32) };
    each(|face| face.set_build(build.clone()));
}

/// The Bluetooth address as text and the seconds since boot, for About.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_info(bt_address: *const u8, uptime: u32) {
    let len = if bt_address.is_null() {
        0
    } else {
        unsafe { core::ffi::CStr::from_ptr(bt_address as *const core::ffi::c_char) }.count_bytes()
    };
    let address = unsafe { text(bt_address, len as u32) };
    each(|face| {
        face.set_bt_address(address.clone());
        face.set_uptime(uptime as i32);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_memory(kib: u32) {
    each(|face| face.set_memory_kib(kib.min(i32::MAX as u32) as i32));
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_face(shown: *const UiFace) {
    if shown.is_null() {
        return;
    }
    let shown = unsafe { *shown };
    each(|face| {
        face.set_watchface(shown.watchface);
        face.set_nightstand_on(shown.nightstand_setting);
        face.set_nightstand(shown.nightstand);
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_alarms(alarms: *const UiAlarm, n: u32) {
    let alarms = if alarms.is_null() {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(alarms, n as usize) }
    };
    let items = alarms
        .iter()
        .map(|a| AlarmItem {
            hour: a.hour as i32,
            minute: a.minute as i32,
            days: a.days as i32,
            on: a.on,
        })
        .collect::<Vec<_>>();
    with_ui(|ui| ui.alarms.set_vec(items));
}

/// The next thing the user did, oldest first; false when there is none.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_next_event(out: *mut UiEvent) -> bool {
    with_ui(|ui| {
        let Some(e) = ui.events.borrow_mut().pop_front() else {
            return false;
        };
        if !out.is_null() {
            unsafe { *out = e };
        }
        true
    })
    .unwrap_or(false)
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_ringing(ringing: i32) {
    each(|face| {
        face.set_ringing_timer(ringing == UI_RINGING_TIMER);
        face.set_alarm_ringing(ringing != UI_RINGING_NONE);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_timer(ms: u32, set_ms: u32, running: bool) {
    each(|face| {
        face.set_timer_ms(ms as i32);
        face.set_timer_set_ms(set_ms as i32);
        face.set_timer_running(running);
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_laps(ms: *const u32, n: u32) {
    let laps = if ms.is_null() {
        &[][..]
    } else {
        unsafe { core::slice::from_raw_parts(ms, n as usize) }
    };
    let laps: Vec<i32> = laps.iter().map(|&m| m as i32).collect();
    each(|face| face.set_stopwatch_laps(Rc::new(VecModel::from(laps.clone())).into()));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_stopwatch(ms: u32, running: bool) {
    each(|face| {
        face.set_stopwatch_ms(ms as i32);
        face.set_stopwatch_running(running);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_app(app: i32) {
    // As show(): the app on show goes before the next one is made.
    #[cfg(feature = "mcu")]
    with_ui(|ui| {
        let face = ui.screens[0].global::<Face>();
        let open = face.get_app();
        if app >= 0 && open >= 0 && open != app {
            face.set_app(-1);
            i_slint_core::window::WindowInner::from_pub(ui.panels[0].window.window())
                .ensure_tree_instantiated();
        }
    });
    each(|face| {
        face.set_app(app);
        face.set_app_depth(0);
    });
}

/// The app on page i of the strip, -1 past its end, and whether that app takes sideways drags
/// of its own. Only a build without a launcher has the strip, and only a watch with the sensor
/// has the Heart Rate or the Compass page.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_get_page(i: u32, sideways: *mut bool) -> i32 {
    let (heart, compass) = with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        (face.get_has_heart_rate(), face.get_has_compass())
    })
    .unwrap_or((false, false));
    let page = PAGES
        .iter()
        .filter(|p| {
            !BUILD_LAUNCHER && (heart || p.0 != HEART_APP) && (compass || p.0 != COMPASS_APP)
        })
        .nth(i as usize);
    if let (Some(p), false) = (page, sideways.is_null()) {
        unsafe { *sideways = p.1 };
    }
    page.map_or(-1, |p| p.0)
}

/// How many pages deep the open app is.
#[unsafe(no_mangle)]
pub extern "C" fn ui_get_app_depth() -> i32 {
    with_ui(|ui| ui.screen(APP).global::<Face>().get_app_depth()).unwrap_or(0)
}

/// Drags the open app's top page px (screen pixels) to the right, showing the page below.
#[unsafe(no_mangle)]
pub extern "C" fn ui_app_peek(px: i32) {
    with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        face.set_peeking(true);
        face.set_peek(px as f32 / ui.screen(APP).window().scale_factor());
    });
}

/// Ends the drag, taking the open app one page back if back; the app resets the peek as it
/// leaves the page, so the page is never drawn back in place.
#[unsafe(no_mangle)]
pub extern "C" fn ui_app_peek_end(back: bool) {
    with_ui(|ui| {
        let face = ui.screen(APP).global::<Face>();
        if back && face.get_app_depth() > 0 {
            face.set_back_count(face.get_back_count() + 1);
        } else {
            face.set_peek(0.0);
            face.set_peeking(false);
        }
    });
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_set_weather(
    city: *const u8,
    city_len: u32,
    days: u32,
    ids: *const i32,
    min_c: *const i32,
    max_c: *const i32,
) {
    let n = if ids.is_null() || min_c.is_null() || max_c.is_null() {
        0
    } else {
        days as usize
    };
    let day = |i: usize| unsafe {
        Day {
            id: *ids.add(i),
            min: *min_c.add(i),
            max: *max_c.add(i),
        }
    };
    let city = unsafe { text(city, city_len) };
    let today = if n > 0 { day(0) } else { Day::default() };
    each(|face| {
        face.set_weather_valid(n > 0);
        face.set_weather_city(city.clone());
        face.set_weather_city_len(city.chars().count() as i32);
        face.set_weather_today(today.clone());
    });
    with_ui(|ui| ui.forecast.set_vec((1..n).map(day).collect::<Vec<_>>()));
}

/// A pop-up is up: the Cortex-M build leaves its black at 80 % to the display.
#[cfg(feature = "mcu")]
#[unsafe(no_mangle)]
pub extern "C" fn ui_has_popup() -> bool {
    with_ui(|ui| {
        let face = ui.screen(OVERLAY).global::<Face>();
        face.get_notification_shown() || face.get_low_battery()
    })
    .unwrap_or(false)
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_is_modal() -> bool {
    with_ui(|ui| {
        let face = ui.screen(OVERLAY).global::<Face>();
        face.get_notification_shown()
            || face.get_low_battery()
            || face.get_passkey() >= 0
            || face.get_alarm_ringing()
            || face.get_restart_hold() > 0
    })
    .unwrap_or(false)
}

/// When the touch handed to ui_touch next was reported, so a velocity is not thrown off by
/// touches queued while the UI was busy.
#[unsafe(no_mangle)]
pub extern "C" fn ui_set_touch_ms(ms: u32) {
    each(|face| face.set_touch_ms(ms as i32));
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_touch(panel: u32, kind: i32, x: i32, y: i32) {
    with_ui(|ui| {
        #[cfg(feature = "mcu")]
        show(ui, panel as usize);
        #[cfg(feature = "mcu")]
        let panel = 0;
        let Some(panel) = ui.panels.get(panel as usize) else {
            return;
        };
        let window = panel.window.window();
        let position = PhysicalPosition::new(x, y).to_logical(window.scale_factor());
        let button = PointerEventButton::Left;
        let dispatch = |event| {
            let _ = window.dispatch_event_with_result(event);
        };
        match kind {
            0 => dispatch(WindowEvent::PointerPressed { position, button }),
            1 => dispatch(WindowEvent::PointerMoved { position }),
            2 => {
                dispatch(WindowEvent::PointerReleased { position, button });
                dispatch(WindowEvent::PointerExited);
            }
            _ => {}
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_set_crown(on: bool) {
    each(|face| face.set_has_crown(on));
}

/// A turn of the crown. Whether a spinner or selector takes it only shows once the change
/// handlers have run, so the scroll it is otherwise waits for ui_tick.
#[unsafe(no_mangle)]
pub extern "C" fn ui_scroll(panel: u32, x: i32, y: i32, dy: i32, steps: i32) {
    with_ui(|ui| {
        let face = ui.screen(panel as usize).global::<Face>();
        let turn = face.get_crown_turn().wrapping_add(1);
        // Turns since the last ui_tick go out as one, unless a change handler has run since.
        let (dy, steps) = match ui
            .turn
            .filter(|t| t.panel == panel && face.get_crown_taken() != t.turn)
        {
            Some(t) => (dy + t.dy, steps + t.steps),
            None => (dy, steps),
        };
        face.set_crown_steps(steps);
        face.set_crown_turn(turn);
        ui.turn = Some(Turn {
            panel,
            x,
            y,
            dy,
            steps,
            turn,
        });
    });
}

/// The scroll of a turn no spinner or selector took.
fn scroll_turn() {
    with_ui(|ui| {
        let Some(Turn {
            panel,
            x,
            y,
            dy,
            turn,
            ..
        }) = ui.turn.take()
        else {
            return;
        };
        if ui.screen(panel as usize).global::<Face>().get_crown_taken() == turn {
            return;
        }
        #[cfg(feature = "mcu")]
        show(ui, panel as usize);
        #[cfg(feature = "mcu")]
        let panel = 0;
        let Some(panel) = ui.panels.get(panel as usize) else {
            return;
        };
        let window = panel.window.window();
        let scale = window.scale_factor();
        let position = PhysicalPosition::new(x, y).to_logical(scale);
        let _ = window.dispatch_event_with_result(WindowEvent::PointerScrolled {
            position,
            delta_x: 0.0,
            delta_y: dy as f32 / scale,
        });
        let _ = window.dispatch_event_with_result(WindowEvent::PointerExited);
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_tick() {
    if with_ui(|_| ()).is_none() {
        return;
    }
    while let Some(id) = with_ui(|ui| pop(&ui.opened)).flatten() {
        ui_show_notification(id);
    }
    let hide = with_ui(|ui| {
        let face = ui.screen(OVERLAY).global::<Face>();
        let id = face.get_notification_id();
        if face.get_notification_shown() && !ui.notes.iter().any(|n| n.id == id) {
            face.set_notification_shown(false);
        }
        !face.get_notification_shown()
    });
    if hide == Some(true) {
        ui_hide_notification();
    }
    slint::platform::update_timers_and_animations();
    scroll_turn();
}

#[unsafe(no_mangle)]
pub extern "C" fn ui_get_next_ms() -> u32 {
    let Some(animating) = with_ui(|ui| {
        ui.panels
            .iter()
            .any(|p| p.window.window().has_active_animations())
    }) else {
        return u32::MAX;
    };
    if animating {
        return 0;
    }
    match slint::platform::duration_until_next_timer_update() {
        Some(d) => d.as_millis().min(u32::MAX as u128) as u32,
        None => u32::MAX,
    }
}

#[cfg(not(feature = "mcu"))]
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_update(
    panel: u32,
    x: *mut u32,
    y: *mut u32,
    w: *mut u32,
    h: *mut u32,
) -> bool {
    with_ui(|ui| {
        let Some(panel) = ui.panels.get_mut(panel as usize) else {
            return false;
        };
        let mut region = None;
        let (layer, stride, width, height) = (&mut *panel.layer, ui.stride, ui.width, ui.height);
        panel.window.draw_if_needed(|renderer| {
            region =
                Some(renderer.render_into_buffer(&mut GpuLayer::new(layer, stride, width, height)))
        });
        let Some(region) = region else { return false };
        let origin = region.bounding_box_origin();
        let size = region.bounding_box_size();
        let x0 = (origin.x.max(0) as usize).min(ui.width);
        let y0 = (origin.y.max(0) as usize).min(ui.height);
        let x1 = (x0 + size.width as usize).min(ui.width);
        let y1 = (y0 + size.height as usize).min(ui.height);
        if x1 == x0 || y1 == y0 {
            return false;
        }
        unsafe {
            for (p, v) in [(x, x0), (y, y0), (w, x1 - x0), (h, y1 - y0)] {
                if !p.is_null() {
                    *p = v as u32;
                }
            }
        }
        true
    })
    .unwrap_or(false)
}

#[cfg(not(feature = "mcu"))]
#[inline(always)]
fn over(src: u32, dst: u32, keep: u32) -> u32 {
    let v = dst * keep + 128;
    src + ((v + (v >> 8)) >> 8)
}

#[cfg(not(feature = "mcu"))]
/// Blends the watchface layer, moved by (dx, dy), and the overlay over buf.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn ui_render(buf: *mut u32, stride_px: u32, dx: i32, dy: i32) {
    with_ui(|ui| {
        let stride = stride_px as usize;
        if buf.is_null() || stride < ui.width {
            return;
        }
        let fb = unsafe { core::slice::from_raw_parts_mut(buf, stride * ui.height) };
        let (w, h) = (ui.width as i32, ui.height as i32);
        for (layer, (dx, dy)) in [
            (&ui.panels[0].layer, (dx.clamp(-w, w), dy.clamp(-h, h))),
            (&ui.panels[OVERLAY].layer, (0, 0)),
        ] {
            let (x0, x1) = (dx.max(0) as usize, (w + dx).min(w) as usize);
            for y in dy.max(0) as usize..(h + dy).min(h) as usize {
                let sy = (y as i32 - dy) as usize;
                let sx = (x0 as i32 - dx) as usize;
                let row = &mut fb[y * stride + x0..y * stride + x1];
                let line = &layer[sy * ui.stride + sx..sy * ui.stride + sx + (x1 - x0)];
                for (d, s) in row.iter_mut().zip(line.iter()) {
                    match s.alpha {
                        0 => {}
                        255 => *d = (s.red as u32) << 16 | (s.green as u32) << 8 | s.blue as u32,
                        a => {
                            let keep = 255 - a as u32;
                            let r = over(s.red as u32, *d >> 16 & 0xff, keep);
                            let g = over(s.green as u32, *d >> 8 & 0xff, keep);
                            let b = over(s.blue as u32, *d & 0xff, keep);
                            *d = r.min(255) << 16 | g.min(255) << 8 | b.min(255);
                        }
                    }
                }
            }
        }
    });
}

#[cfg(not(feature = "mcu"))]
#[unsafe(no_mangle)]
pub extern "C" fn ui_repaint(panel: u32, gpu: bool) {
    with_ui(|ui| {
        let Some(panel) = ui.panels.get_mut(panel as usize) else {
            return;
        };
        let (layer, stride, width, height) = (&mut *panel.layer, ui.stride, ui.width, ui.height);
        panel.window.request_redraw();
        panel.window.draw_if_needed(|renderer| {
            renderer.set_repaint_buffer_type(RepaintBufferType::NewBuffer);
            if gpu {
                renderer.render_into_buffer(&mut GpuLayer::new(layer, stride, width, height));
                paint::finish();
            } else {
                renderer.render_into_buffer(&mut GpuLayer::software(layer, stride, height));
            }
            renderer.set_repaint_buffer_type(RepaintBufferType::ReusedBuffer);
        });
    });
}

/// Text of `min_px` and over placed at `bins` (1, 2 or 4) positions per
/// pixel, from the next repaint.
#[cfg(glyph_bins)]
#[unsafe(no_mangle)]
pub extern "C" fn ui_glyph_bins(bins: u32, min_px: u32) {
    i_slint_renderer_software::set_subpixel_bins(bins, min_px);
}

unsafe extern "C" {
    #[cfg(feature = "mcu")]
    fn ui_draw_begin(x: u32, y: u32, w: u32, h: u32);
    #[cfg(feature = "mcu")]
    fn ui_draw_line(y: u32, x: u32, w: u32, rgb565: *const u16);
    #[cfg(feature = "mcu")]
    fn ui_draw_end();
    #[cfg(feature = "mcu")]
    fn ui_line_under(y: u32, x: u32, w: u32, rgb565: *mut u16);
    #[cfg(feature = "mcu")]
    fn ui_line_over(y: u32, x: u32, w: u32, rgb565: *mut u16);
}

/// The display as Slint's line buffer: each run of a line goes out as it is drawn.
#[cfg(feature = "mcu")]
struct Display<'a> {
    line: &'a mut [slint::platform::software_renderer::Rgb565Pixel],
    started: bool,
}

#[cfg(feature = "mcu")]
impl slint::platform::software_renderer::LineBufferProvider for &mut Display<'_> {
    type TargetPixel = slint::platform::software_renderer::Rgb565Pixel;

    fn begin(&mut self, region: &slint::platform::software_renderer::PhysicalRegion) {
        let (origin, size) = (region.bounding_box_origin(), region.bounding_box_size());
        if size.width > 0 && size.height > 0 {
            self.started = true;
            unsafe { ui_draw_begin(origin.x as u32, origin.y as u32, size.width, size.height) };
        }
    }

    fn process_line(
        &mut self,
        line: usize,
        range: core::ops::Range<usize>,
        render_fn: impl FnOnce(&mut [Self::TargetPixel]),
    ) {
        let px = &mut self.line[..range.len()];
        render_fn(px);
        unsafe {
            ui_line_over(
                line as u32,
                range.start as u32,
                px.len() as u32,
                px.as_mut_ptr() as *mut u16,
            );
            ui_draw_line(
                line as u32,
                range.start as u32,
                px.len() as u32,
                px.as_ptr() as *const u16,
            );
        }
    }

    fn fill_background(line: usize, start: usize, buffer: &mut [Self::TargetPixel]) -> bool {
        unsafe {
            ui_line_under(
                line as u32,
                start as u32,
                buffer.len() as u32,
                buffer.as_mut_ptr() as *mut u16,
            )
        };
        if BUILD_HEART || BUILD_STEPS || BUILD_ACTIVITY {
            crate::arc::paint(line, start, buffer);
        }
        crate::ring::paint(line, start, buffer);
        true
    }
}

#[cfg(feature = "mcu")]
#[unsafe(no_mangle)]
pub extern "C" fn ui_set_shift(dx: i32, dy: i32) {
    with_ui(|ui| {
        for screen in &ui.screens {
            let k = screen.window().scale_factor();
            screen.global::<Face>().set_shift_x(dx as f32 / k);
            screen.global::<Face>().set_shift_y(dy as f32 / k);
        }
    });
}

/// Has the next draw of window draw this box again.
#[cfg(feature = "mcu")]
fn mark_dirty(window: &MinimalSoftwareWindow, x: u32, y: u32, w: u32, h: u32) {
    use i_slint_core::lengths::{LogicalPoint, LogicalRect, LogicalSize};
    let k = window.window().scale_factor();
    let mut region = i_slint_core::partial_renderer::DirtyRegion::default();
    region.add_rect(LogicalRect::new(
        LogicalPoint::new(x as f32 / k, y as f32 / k),
        LogicalSize::new(w as f32 / k, h as f32 / k),
    ));
    window.renderer().mark_dirty_region(region);
    window.request_redraw();
}

/// Has the next ui_draw draw this box again, for what the display draws over the UI.
#[cfg(feature = "mcu")]
#[unsafe(no_mangle)]
pub extern "C" fn ui_mark_dirty(x: u32, y: u32, w: u32, h: u32) {
    with_ui(|ui| mark_dirty(&ui.panels[0].window, x, y, w, h));
}

/// Draws what changed on panel, or all of it if whole, straight to the display, showing panel
/// first if the window shows another screen; false if nothing changed.
#[cfg(feature = "mcu")]
#[unsafe(no_mangle)]
pub extern "C" fn ui_draw(panel: u32, whole: bool) -> bool {
    with_ui(|ui| {
        show(ui, panel as usize);
        let mut display = Display {
            line: &mut ui.line,
            started: false,
        };
        let window = &ui.panels[0].window;
        // Marked rather than drawn as a new buffer: going back to a reused one clears the
        // renderer's cache, which makes the draw after this one whole too.
        if whole {
            let size = window.size();
            mark_dirty(window, 0, 0, size.width, size.height);
        }
        // A screen made in this draw tells the ring and arc where they are as it starts, so it is
        // made first: shown before that, they would wait for the next draw.
        i_slint_core::window::WindowInner::from_pub(window.window()).ensure_tree_instantiated();
        let digital = !BUILD_CLASSIC || ui.screens[0].global::<Face>().get_watchface() == 0;
        crate::ring::show(ui.shown == 0 && digital, |x, y, w, h| {
            mark_dirty(window, x, y, w, h)
        });
        if BUILD_HEART || BUILD_STEPS || BUILD_ACTIVITY {
            let app = ui.screens[0].global::<Face>().get_app();
            let arc = ui.shown == APP
                && ((BUILD_HEART && app == HEART_APP)
                    || (BUILD_STEPS && app == STEPS_APP)
                    || (BUILD_ACTIVITY && app == ACTIVITY_APP));
            if let Some((x, y, w, h)) = crate::arc::show(arc) {
                mark_dirty(window, x, y, w, h);
            }
        }
        window.draw_if_needed(|renderer| {
            // The RM69090 takes windows only at even columns and rows.
            renderer.set_dirty_region_alignment(2, 2);
            renderer.render_by_line(&mut display);
        });
        if display.started {
            unsafe { ui_draw_end() };
        }
        display.started
    })
    .unwrap_or(false)
}
