// Enumerate through Vulkan so saved names match the runtime's [gfx] gpu lookup.
use ash::{vk, Entry};

#[tauri::command]
pub async fn list_gpus() -> Result<Vec<String>, String> {
    tauri::async_runtime::spawn_blocking(enumerate)
        .await
        .map_err(|e| e.to_string())?
}

fn enumerate() -> Result<Vec<String>, String> {
    // SAFETY: the loader outlives the instance. Physical devices belong to this
    // instance and all names are copied before destroying it, including on error.
    unsafe {
        #[cfg(windows)]
        let loader = Entry::load_from(std::path::PathBuf::from(
            std::env::var_os("SystemRoot").ok_or("Missing SystemRoot")?
        ).join("System32").join("vulkan-1.dll"));
        #[cfg(not(windows))]
        let loader = Entry::load();
        let entry = loader.map_err(|e| e.to_string())?;
        let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_1);
        let info = vk::InstanceCreateInfo::default().application_info(&app);
        let instance = entry.create_instance(&info, None).map_err(|e| e.to_string())?;
        let result = instance.enumerate_physical_devices().map(|devices| {
            let mut names = Vec::new();
            for device in devices {
                let props = instance.get_physical_device_properties(device);
                if let Ok(name) = props.device_name_as_c_str() {
                    let name = name.to_string_lossy().into_owned();
                    if !name.is_empty() && !names.contains(&name) {
                        names.push(name);
                    }
                }
            }
            names
        });
        instance.destroy_instance(None);
        result.map_err(|e| e.to_string())
    }
}
