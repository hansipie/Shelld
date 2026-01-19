use std::path::PathBuf;

#[derive(Debug, Clone)]
pub struct Config {
    /// Unix socket path
    pub socket_path: PathBuf,

    /// TCP address (if set, disables Unix socket)
    pub tcp_addr: Option<String>,

    /// Default shell to use
    pub default_shell: String,

    /// Default command timeout in milliseconds
    pub default_timeout_ms: u64,
}

impl Default for Config {
    fn default() -> Self {
        let uid = nix::unistd::getuid();
        let socket_path = PathBuf::from(format!("/run/user/{}/shelld.sock", uid));

        let default_shell = std::env::var("SHELL").unwrap_or_else(|_| "/bin/sh".to_string());

        Self {
            socket_path,
            tcp_addr: None,
            default_shell,
            default_timeout_ms: 30_000,
        }
    }
}

impl Config {
    pub fn from_args() -> Self {
        // TODO: Parse CLI arguments
        Self::default()
    }
}
