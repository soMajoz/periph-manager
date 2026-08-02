use std::thread;

use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::LibraryLoader::*;
use windows::Win32::UI::WindowsAndMessaging::*;

pub struct NotificationDisplay;

impl NotificationDisplay {
    pub fn trigger_badge(primary_text: &str, auxiliary_text: &str, rgb_accent: (u8, u8, u8)) {
        let text_primary = primary_text.to_string();
        let text_aux = auxiliary_text.to_string();

        thread::spawn(move || {
            unsafe {
                Self::execute_layered_win32(&text_primary, &text_aux, rgb_accent);
            }
        });
    }

    unsafe fn execute_layered_win32(primary: &str, auxiliary: &str, rgb: (u8, u8, u8)) {
        let instance_mod = GetModuleHandleW(None).unwrap_or_default();
        let instance: HINSTANCE = instance_mod.into();
        let class_ident = w!("SystemBadgeNoticeClass");

        let mut wc: WNDCLASSW = std::mem::zeroed();
        wc.lpfnWndProc = Some(message_handler);
        wc.hInstance = instance;
        wc.hbrBackground = CreateSolidBrush(COLORREF(0x00201A18)); // Dark neutral charcoal background RGB(24, 26, 32)
        wc.lpszClassName = PCWSTR(class_ident.as_ptr());

        let _ = RegisterClassW(&wc);

        // Adapt coordinates directly from physical system screen resolution
        let screen_width = GetSystemMetrics(SM_CXSCREEN);
        let screen_height = GetSystemMetrics(SM_CYSCREEN);

        let badge_width = 310;
        let badge_height = 85;
        let offset_x = screen_width - badge_width - 25;
        let offset_y = screen_height - badge_height - 75;

        // TOPMOST, NOACTIVATE (zero input disruption), TOOLWINDOW (invisible on taskbar)
        let ex_style = WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        let window_style = WS_POPUP | WS_VISIBLE;

        let encoded_title = HSTRING::from(format!("{}|{}|{},{},{}", primary, auxiliary, rgb.0, rgb.1, rgb.2));

        let hwnd_res = CreateWindowExW(
            ex_style,
            class_ident,
            &encoded_title,
            window_style,
            offset_x,
            offset_y,
            badge_width,
            badge_height,
            None,
            None,
            instance,
            None,
        );

        let hwnd = match hwnd_res {
            Ok(h) => h,
            Err(_) => return,
        };

        // Keep the profile-cycle badge on the physical monitor while excluding it
        // from supported screen-recording and capture APIs.
        let _ = SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE);

        // Auto-dismiss notification badge after 1800ms
        let _ = SetTimer(hwnd, 1, 1800, None);

        let mut msg: MSG = std::mem::zeroed();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}

unsafe extern "system" fn message_handler(hwnd: HWND, msg: u32, w_param: WPARAM, l_param: LPARAM) -> LRESULT {
    match msg {
        WM_TIMER => {
            if w_param.0 == 1 {
                let _ = KillTimer(hwnd, 1);
                let _ = DestroyWindow(hwnd);
            }
            LRESULT(0)
        }
        WM_DESTROY => {
            PostQuitMessage(0);
            LRESULT(0)
        }
        WM_PAINT => {
            let mut ps: PAINTSTRUCT = std::mem::zeroed();
            let hdc = BeginPaint(hwnd, &mut ps);

            let mut buf = [0u16; 512];
            GetWindowTextW(hwnd, &mut buf);
            let raw_data = String::from_utf16_lossy(&buf);
            let raw_data = raw_data.trim_end_matches('\0');

            let segments: Vec<&str> = raw_data.split('|').collect();
            let primary_title = if segments.is_empty() { "System Controller" } else { segments[0] };
            let sub_title = if segments.len() > 1 { segments[1] } else { "Active Interface" };

            let mut color_ref = COLORREF(0x00FFFFFF); // Default light
            if segments.len() > 2 {
                let rgb_vals: Vec<u32> = segments[2].split(',').filter_map(|s| s.parse().ok()).collect();
                if rgb_vals.len() == 3 {
                    let r = rgb_vals[0] & 0xFF;
                    let g = (rgb_vals[1] & 0xFF) << 8;
                    let b = (rgb_vals[2] & 0xFF) << 16;
                    color_ref = COLORREF(r | g | b);
                }
            }

            SetBkMode(hdc, TRANSPARENT);

            let rect = ps.rcPaint;
            let border_brush = CreateSolidBrush(color_ref);
            let _ = FrameRect(hdc, &rect, border_brush);
            let _ = DeleteObject(border_brush);

            let font_ident = w!("Segoe UI");
            let title_font = CreateFontW(
                24, 0, 0, 0, FW_BOLD.0 as i32, 0, 0, 0,
                DEFAULT_CHARSET.0 as u32,
                OUT_DEFAULT_PRECIS.0 as u32,
                CLIP_DEFAULT_PRECIS.0 as u32,
                CLEARTYPE_QUALITY.0 as u32,
                (DEFAULT_PITCH.0 | FF_DONTCARE.0) as u32,
                PCWSTR(font_ident.as_ptr()),
            );
            let old_font = SelectObject(hdc, title_font);
            SetTextColor(hdc, color_ref);

            let mut title_bounds = RECT { left: rect.left + 15, top: rect.top + 12, right: rect.right - 10, bottom: rect.top + 45 };
            let title_utf = HSTRING::from(primary_title);
            let _ = DrawTextW(hdc, &mut title_utf.as_wide().to_vec(), &mut title_bounds, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

            let sub_font = CreateFontW(
                17, 0, 0, 0, FW_NORMAL.0 as i32, 0, 0, 0,
                DEFAULT_CHARSET.0 as u32,
                OUT_DEFAULT_PRECIS.0 as u32,
                CLIP_DEFAULT_PRECIS.0 as u32,
                CLEARTYPE_QUALITY.0 as u32,
                (DEFAULT_PITCH.0 | FF_DONTCARE.0) as u32,
                PCWSTR(font_ident.as_ptr()),
            );
            SelectObject(hdc, sub_font);
            SetTextColor(hdc, COLORREF(0x00CCCCCC));

            let mut sub_bounds = RECT { left: rect.left + 15, top: rect.top + 45, right: rect.right - 10, bottom: rect.bottom - 12 };
            let sub_utf = HSTRING::from(sub_title);
            let _ = DrawTextW(hdc, &mut sub_utf.as_wide().to_vec(), &mut sub_bounds, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

            SelectObject(hdc, old_font);
            let _ = DeleteObject(title_font);
            let _ = DeleteObject(sub_font);

            let _ = EndPaint(hwnd, &ps);
            LRESULT(0)
        }
        _ => DefWindowProcW(hwnd, msg, w_param, l_param)
    }
}
