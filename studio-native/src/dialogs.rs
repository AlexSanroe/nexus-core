//! Native file and folder pickers plus a portable path prompt.
//!
//! On Windows the real Win32 common dialogs are used (`GetOpenFileNameW`,
//! `GetSaveFileNameW`, `SHBrowseForFolderW`) so RUNEX Studio looks and behaves
//! like a native desktop application. Other platforms fall back to an in-app
//! text prompt whose validation is unit-tested and shared with the Windows
//! error paths. Dialogs never run inside a frame's hot path; the app invokes
//! them from menu actions, which is why they are allowed to be modal.

use std::path::{Path, PathBuf};

/// True when the build can show real operating-system file pickers.
pub const NATIVE_DIALOGS: bool = cfg!(windows);

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileFilter {
    pub label: String,
    /// Extensions without a leading dot. Empty means "all files".
    pub extensions: Vec<String>,
}

impl FileFilter {
    pub fn new(label: impl Into<String>, extensions: &[&str]) -> Self {
        Self {
            label: label.into(),
            extensions: extensions
                .iter()
                .map(|e| e.trim_start_matches('.').to_ascii_lowercase())
                .collect(),
        }
    }

    pub fn all() -> Self {
        Self::new("All files", &["*"])
    }

    pub fn runex() -> Self {
        Self::new("RUNEX / Rust", &["rx", "rs", "toml", "md", "json"])
    }

    pub fn rx_only() -> Self {
        Self::new("RUNEX scripts (*.rx)", &["rx"])
    }

    /// Pattern list understood by the Win32 common dialogs (`*.rx;*.rs`).
    pub fn win32_pattern(&self) -> String {
        if self.extensions.is_empty() || self.extensions.iter().any(|e| e == "*") {
            return "*.*".to_string();
        }
        self.extensions
            .iter()
            .map(|e| format!("*.{e}"))
            .collect::<Vec<_>>()
            .join(";")
    }

    /// First usable extension, used as the dialog's default extension.
    pub fn default_extension(&self) -> Option<&str> {
        self.extensions
            .iter()
            .map(String::as_str)
            .find(|e| !e.is_empty() && *e != "*")
    }
}

#[derive(Clone, Debug, Default)]
pub struct DialogResult {
    pub path: Option<PathBuf>,
    pub cancelled: bool,
    pub error: Option<String>,
}

impl DialogResult {
    pub fn picked(path: PathBuf) -> Self {
        Self {
            path: Some(path),
            cancelled: false,
            error: None,
        }
    }

    pub fn cancelled() -> Self {
        Self {
            path: None,
            cancelled: true,
            error: None,
        }
    }

    pub fn failed(message: impl Into<String>) -> Self {
        Self {
            path: None,
            cancelled: false,
            error: Some(message.into()),
        }
    }
}

/// Show the native open-file dialog. Returns `cancelled` when the user closes
/// the dialog without picking a file.
pub fn open_file(title: &str, filters: &[FileFilter], start_dir: Option<&Path>) -> DialogResult {
    platform::open_file(title, filters, start_dir)
}

/// Show the native save-file dialog.
pub fn save_file(
    title: &str,
    filters: &[FileFilter],
    start_dir: Option<&Path>,
    suggested_name: Option<&str>,
) -> DialogResult {
    platform::save_file(title, filters, start_dir, suggested_name)
}

/// Show the native folder picker.
pub fn pick_folder(title: &str, start_dir: Option<&Path>) -> DialogResult {
    platform::pick_folder(title, start_dir)
}

pub fn open_directory_of(path: &Path) -> DialogResult {
    let dir = if path.is_dir() {
        path.to_path_buf()
    } else {
        path.parent().map(Path::to_path_buf).unwrap_or_default()
    };
    pick_folder("Open folder", Some(&dir))
}

// ---------------------------------------------------------------------------
// Portable path prompt
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PromptAction {
    OpenFile,
    SaveFile,
    PickFolder,
    NewFile,
    NewFolder,
}

impl PromptAction {
    pub fn title(self) -> &'static str {
        match self {
            PromptAction::OpenFile => "Open file",
            PromptAction::SaveFile => "Save file as",
            PromptAction::PickFolder => "Open folder",
            PromptAction::NewFile => "New file",
            PromptAction::NewFolder => "New folder",
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            PromptAction::PickFolder => "Folder path",
            _ => "File path",
        }
    }

    pub fn wants_directory(self) -> bool {
        matches!(self, PromptAction::PickFolder | PromptAction::NewFolder)
    }

    pub fn creates_something(self) -> bool {
        matches!(self, PromptAction::NewFile | PromptAction::NewFolder)
    }
}

/// Small validated text prompt used when native pickers are unavailable.
#[derive(Clone, Debug)]
pub struct TextPrompt {
    pub action: PromptAction,
    pub title: String,
    pub label: String,
    pub value: String,
    pub error: Option<String>,
}

impl TextPrompt {
    pub fn new(action: PromptAction, base: Option<&Path>) -> Self {
        let mut value = base
            .map(|p| {
                let mut text = p.to_string_lossy().to_string();
                let ends_sep = text.ends_with('/') || text.ends_with('\\');
                if !ends_sep {
                    text.push(std::path::MAIN_SEPARATOR);
                }
                text
            })
            .unwrap_or_default();
        if value.is_empty() {
            value = if cfg!(windows) {
                "C:\\".to_string()
            } else {
                "/".to_string()
            };
        }
        Self {
            action,
            title: action.title().to_string(),
            label: action.label().to_string(),
            value,
            error: None,
        }
    }

    /// Validate the current text. The prompt stays open on error.
    pub fn submit(&mut self) -> Option<PathBuf> {
        match validate_path_input(&self.value, self.action) {
            Ok(path) => {
                self.error = None;
                Some(path)
            }
            Err(message) => {
                self.error = Some(message);
                None
            }
        }
    }
}

/// Shared validation: trims quotes and whitespace, rejects empty input and
/// characters Windows cannot store in a file name.
pub fn validate_path_input(raw: &str, action: PromptAction) -> Result<PathBuf, String> {
    let mut text = raw.trim();
    if text.len() >= 2
        && ((text.starts_with('"') && text.ends_with('"'))
            || (text.starts_with('\'') && text.ends_with('\'')))
    {
        text = &text[1..text.len() - 1];
        text = text.trim();
    }
    if text.is_empty() {
        return Err("Enter a path first.".to_string());
    }
    let path = PathBuf::from(text);
    if path.file_name().is_none() && !action.wants_directory() {
        return Err("That path does not contain a file name.".to_string());
    }
    if cfg!(windows) {
        let last = text
            .rsplit(['/', '\\'])
            .find(|part| !part.is_empty())
            .unwrap_or("");
        if action.creates_something() && (last.is_empty() || last == "." || last == "..") {
            return Err("Choose a real file or folder name.".to_string());
        }
        if last == "." || last == ".." {
            return Err("Choose a real file or folder name.".to_string());
        }
        if let Some(bad) = bad_windows_char(last) {
            return Err(format!("'{bad}' cannot be used in a Windows file name."));
        }
    }
    Ok(path)
}

/// Returns the first invalid Windows filename character, if any.
pub fn bad_windows_char(name: &str) -> Option<char> {
    name.chars()
        .find(|c| matches!(c, '<' | '>' | ':' | '"' | '|' | '?' | '*') || (*c as u32) < 0x20)
}

#[cfg(windows)]
mod platform {
    use super::{DialogResult, FileFilter};
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStrExt;
    use std::path::{Path, PathBuf};
    use std::ptr;

    const OFN_EXPLORER: u32 = 0x0008_0000;
    const OFN_NOCHANGEDIR: u32 = 0x0000_0008;
    const OFN_PATHMUSTEXIST: u32 = 0x0000_0800;
    const OFN_FILEMUSTEXIST: u32 = 0x0000_1000;
    const OFN_OVERWRITEPROMPT: u32 = 0x0000_0002;
    const OFN_HIDEREADONLY: u32 = 0x0000_0004;
    const BIF_RETURNONLYFSDIRS: u32 = 0x0000_0001;
    const BIF_NEWDIALOGSTYLE: u32 = 0x0000_0040;
    const BIF_EDITBOX: u32 = 0x0000_0010;

    #[repr(C)]
    struct OpenFileNameW {
        struct_size: u32,
        owner: *mut c_void,
        instance: *mut c_void,
        filter: *const u16,
        custom_filter: *mut u16,
        max_custom_filter: u32,
        filter_index: u32,
        file: *mut u16,
        max_file: u32,
        file_title: *mut u16,
        max_file_title: u32,
        initial_dir: *const u16,
        title: *const u16,
        flags: u32,
        file_offset: u16,
        file_extension: u16,
        default_ext: *const u16,
        custom_data: isize,
        hook: *mut c_void,
        template_name: *const u16,
        reserved: *mut c_void,
        reserved_u32: u32,
        flags_ex: u32,
    }

    #[repr(C)]
    struct BrowseInfoW {
        owner: *mut c_void,
        root: *const c_void,
        display_name: *mut u16,
        title: *const u16,
        flags: u32,
        callback: *mut c_void,
        callback_data: isize,
        image: i32,
    }

    #[link(name = "comdlg32")]
    extern "system" {
        fn GetOpenFileNameW(ofn: *mut OpenFileNameW) -> i32;
        fn GetSaveFileNameW(ofn: *mut OpenFileNameW) -> i32;
        fn CommDlgExtendedError() -> u32;
    }

    #[link(name = "shell32")]
    extern "system" {
        fn SHBrowseForFolderW(info: *mut BrowseInfoW) -> *mut c_void;
        fn SHGetPathFromIDListW(pidl: *const c_void, path: *mut u16) -> i32;
    }

    #[link(name = "ole32")]
    extern "system" {
        fn CoInitializeEx(reserved: *mut c_void, mode: u32) -> i32;
        fn CoUninitialize();
        fn CoTaskMemFree(ptr: *mut c_void);
    }

    #[link(name = "user32")]
    extern "system" {
        fn GetActiveWindow() -> *mut c_void;
    }

    fn wide(text: &str) -> Vec<u16> {
        std::ffi::OsStr::new(text)
            .encode_wide()
            .chain(std::iter::once(0))
            .collect()
    }

    fn filter_wide(filters: &[FileFilter]) -> Vec<u16> {
        let mut out = Vec::new();
        for filter in filters {
            out.extend(filter.label.encode_utf16());
            out.push(0);
            out.extend(filter.win32_pattern().encode_utf16());
            out.push(0);
        }
        if out.is_empty() {
            out.extend("All files".encode_utf16());
            out.push(0);
            out.extend("*.*".encode_utf16());
            out.push(0);
        }
        out.push(0);
        out
    }

    fn read_buffer(buffer: &[u16]) -> Option<PathBuf> {
        let len = buffer.iter().position(|&c| c == 0).unwrap_or(buffer.len());
        if len == 0 {
            return None;
        }
        let text = String::from_utf16_lossy(&buffer[..len]);
        if text.trim().is_empty() {
            None
        } else {
            Some(PathBuf::from(text))
        }
    }

    fn empty_ofn(filter: &[u16], title: &[u16], buffer: &mut [u16]) -> OpenFileNameW {
        OpenFileNameW {
            struct_size: std::mem::size_of::<OpenFileNameW>() as u32,
            owner: unsafe { GetActiveWindow() },
            instance: ptr::null_mut(),
            filter: filter.as_ptr(),
            custom_filter: ptr::null_mut(),
            max_custom_filter: 0,
            filter_index: 1,
            file: buffer.as_mut_ptr(),
            max_file: buffer.len() as u32,
            file_title: ptr::null_mut(),
            max_file_title: 0,
            initial_dir: ptr::null(),
            title: title.as_ptr(),
            flags: 0,
            file_offset: 0,
            file_extension: 0,
            default_ext: ptr::null(),
            custom_data: 0,
            hook: ptr::null_mut(),
            template_name: ptr::null(),
            reserved: ptr::null_mut(),
            reserved_u32: 0,
            flags_ex: 0,
        }
    }

    fn initial_dir_wide(start: Option<&Path>) -> Vec<u16> {
        start.map(|p| wide(&p.to_string_lossy())).unwrap_or_default()
    }

    pub fn open_file(title: &str, filters: &[FileFilter], start_dir: Option<&Path>) -> DialogResult {
        let filter = filter_wide(filters);
        let title = wide(title);
        let initial = initial_dir_wide(start_dir);
        let mut buffer = vec![0u16; 32_768];
        let mut ofn = empty_ofn(&filter, &title, &mut buffer);
        ofn.flags = OFN_EXPLORER
            | OFN_NOCHANGEDIR
            | OFN_PATHMUSTEXIST
            | OFN_FILEMUSTEXIST
            | OFN_HIDEREADONLY;
        if !initial.is_empty() {
            ofn.initial_dir = initial.as_ptr();
        }
        if let Some(ext) = filters.iter().find_map(FileFilter::default_extension) {
            let ext = wide(ext);
            ofn.default_ext = ext.as_ptr();
            let ok = unsafe { GetOpenFileNameW(&mut ofn) };
            if ok == 0 {
                return failure();
            }
        } else {
            let ok = unsafe { GetOpenFileNameW(&mut ofn) };
            if ok == 0 {
                return failure();
            }
        }
        match read_buffer(&buffer) {
            Some(path) => DialogResult::picked(path),
            None => DialogResult::failed("The dialog returned an empty path."),
        }
    }

    pub fn save_file(
        title: &str,
        filters: &[FileFilter],
        start_dir: Option<&Path>,
        suggested_name: Option<&str>,
    ) -> DialogResult {
        let filter = filter_wide(filters);
        let title = wide(title);
        let initial = initial_dir_wide(start_dir);
        let mut buffer = vec![0u16; 32_768];
        if let Some(name) = suggested_name {
            let seed: Vec<u16> = name.encode_utf16().take(buffer.len() - 1).collect();
            buffer[..seed.len()].copy_from_slice(&seed);
        }
        let mut ofn = empty_ofn(&filter, &title, &mut buffer);
        ofn.flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT;
        if !initial.is_empty() {
            ofn.initial_dir = initial.as_ptr();
        }
        if let Some(ext) = filters.iter().find_map(FileFilter::default_extension) {
            let ext = wide(ext);
            ofn.default_ext = ext.as_ptr();
            let ok = unsafe { GetSaveFileNameW(&mut ofn) };
            if ok == 0 {
                return failure();
            }
        } else {
            let ok = unsafe { GetSaveFileNameW(&mut ofn) };
            if ok == 0 {
                return failure();
            }
        }
        match read_buffer(&buffer) {
            Some(path) => DialogResult::picked(path),
            None => DialogResult::failed("The dialog returned an empty path."),
        }
    }

    pub fn pick_folder(title: &str, start_dir: Option<&Path>) -> DialogResult {
        // New-style shell folder pickers need COM on the calling thread.
        let hr = unsafe { CoInitializeEx(ptr::null_mut(), 2) };
        let owned_com = hr == 0 || hr == 1;
        let title = wide(title);
        let mut display = vec![0u16; 1024];
        let mut info = BrowseInfoW {
            owner: unsafe { GetActiveWindow() },
            root: ptr::null(),
            display_name: display.as_mut_ptr(),
            title: title.as_ptr(),
            flags: BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_EDITBOX,
            callback: ptr::null_mut(),
            callback_data: 0,
            image: 0,
        };
        let _ = start_dir; // SHBrowseForFolderW selects the last folder itself.
        let pidl = unsafe { SHBrowseForFolderW(&mut info) };
        if pidl.is_null() {
            if owned_com {
                unsafe { CoUninitialize() };
            }
            return DialogResult::cancelled();
        }
        let mut path_buf = vec![0u16; 32_768];
        let ok = unsafe { SHGetPathFromIDListW(pidl, path_buf.as_mut_ptr()) };
        unsafe { CoTaskMemFree(pidl) };
        if owned_com {
            unsafe { CoUninitialize() };
        }
        if ok == 0 {
            return DialogResult::failed("Windows could not turn that folder into a path.");
        }
        match read_buffer(&path_buf) {
            Some(path) => DialogResult::picked(path),
            None => DialogResult::failed("The folder dialog returned an empty path."),
        }
    }

    fn failure() -> DialogResult {
        let code = unsafe { CommDlgExtendedError() };
        if code == 0 {
            DialogResult::cancelled()
        } else {
            DialogResult::failed(format!("Windows dialog error 0x{code:08X}."))
        }
    }
}

#[cfg(not(windows))]
mod platform {
    use super::{DialogResult, FileFilter, NATIVE_DIALOGS};
    use std::path::Path;

    fn unavailable() -> DialogResult {
        debug_assert!(!NATIVE_DIALOGS);
        DialogResult::failed("Native pickers are not available here; type a path instead.")
    }

    pub fn open_file(_: &str, _: &[FileFilter], _: Option<&Path>) -> DialogResult {
        unavailable()
    }

    pub fn save_file(_: &str, _: &[FileFilter], _: Option<&Path>, _: Option<&str>) -> DialogResult {
        unavailable()
    }

    pub fn pick_folder(_: &str, _: Option<&Path>) -> DialogResult {
        unavailable()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn filters_produce_win32_patterns() {
        let rx = FileFilter::rx_only();
        assert_eq!(rx.label, "RUNEX scripts (*.rx)");
        assert_eq!(rx.win32_pattern(), "*.rx");
        assert_eq!(rx.default_extension(), Some("rx"));
        let all = FileFilter::all();
        assert_eq!(all.win32_pattern(), "*.*");
        assert_eq!(all.default_extension(), None);
        let mixed = FileFilter::new("Code", &[".RS", "toml", "md"]);
        assert_eq!(mixed.extensions, vec!["rs", "toml", "md"]);
        assert_eq!(mixed.win32_pattern(), "*.rs;*.toml;*.md");
    }

    #[test]
    fn path_validation_trims_quotes_and_rejects_empty() {
        assert!(validate_path_input("", PromptAction::OpenFile).is_err());
        assert!(validate_path_input("   ", PromptAction::PickFolder).is_err());
        let p = validate_path_input("  \"C:\\temp\\demo.rx\"  ", PromptAction::OpenFile).unwrap();
        assert_eq!(p, PathBuf::from("C:\\temp\\demo.rx"));
        assert!(validate_path_input("bad|name.rx", PromptAction::SaveFile).is_err());
        assert!(validate_path_input("ok-name.rx", PromptAction::SaveFile).is_ok());
    }

    #[test]
    fn windows_name_rules_are_reported() {
        #[cfg(windows)]
        {
            assert_eq!(bad_windows_char("a<b.rx"), Some('<'));
            assert_eq!(bad_windows_char("a*b.rx"), Some('*'));
            assert_eq!(bad_windows_char("clean.rx"), None);
            assert!(validate_path_input(".", PromptAction::NewFolder).is_err());
            assert!(validate_path_input("..", PromptAction::NewFolder).is_err());
        }
    }

    #[test]
    fn text_prompt_keeps_errors_inline() {
        let mut prompt = TextPrompt::new(PromptAction::NewFile, Some(Path::new("C:\\work")));
        assert_eq!(prompt.value, "C:\\work\\");
        prompt.value = "  ".into();
        assert!(prompt.submit().is_none());
        assert!(prompt.error.is_some());
        prompt.value = "C:\\work\\main.rx".into();
        let path = prompt.submit().expect("valid path");
        assert!(path.ends_with("main.rx"));
        assert!(prompt.error.is_none());
    }

    #[test]
    fn prompt_action_metadata_is_consistent() {
        for action in [
            PromptAction::OpenFile,
            PromptAction::SaveFile,
            PromptAction::PickFolder,
            PromptAction::NewFile,
            PromptAction::NewFolder,
        ] {
            assert!(!action.title().is_empty());
            assert!(!action.label().is_empty());
        }
        assert!(PromptAction::PickFolder.wants_directory());
        assert!(PromptAction::NewFolder.creates_something());
        assert!(!PromptAction::OpenFile.creates_something());
        assert_eq!(DialogResult::cancelled().cancelled, true);
        assert_eq!(DialogResult::failed("x").error.as_deref(), Some("x"));
    }
}
