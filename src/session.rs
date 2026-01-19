use crate::error::{Result, ShelldError};
use portable_pty::{native_pty_system, CommandBuilder, PtySize};
use std::collections::HashMap;
use std::io::{Read, Write};
use std::sync::Arc;
use tokio::sync::Mutex;
use uuid::Uuid;

/// Represents a shell session with a PTY
pub struct Session {
    pub id: String,
    pub shell: String,
    pty_pair: portable_pty::PtyPair,
    writer: Box<dyn Write + Send>,
    reader: Box<dyn Read + Send>,
}

impl Session {
    /// Create a new shell session
    pub fn new(shell: &str) -> Result<Self> {
        let pty_system = native_pty_system();

        let pty_pair = pty_system
            .openpty(PtySize {
                rows: 24,
                cols: 80,
                pixel_width: 0,
                pixel_height: 0,
            })
            .map_err(|e| ShelldError::PtyError(e.to_string()))?;

        let cmd = CommandBuilder::new(shell);
        let _child = pty_pair
            .slave
            .spawn_command(cmd)
            .map_err(|e| ShelldError::PtyError(e.to_string()))?;

        let writer = pty_pair
            .master
            .take_writer()
            .map_err(|e| ShelldError::PtyError(e.to_string()))?;

        let reader = pty_pair
            .master
            .try_clone_reader()
            .map_err(|e| ShelldError::PtyError(e.to_string()))?;

        Ok(Self {
            id: Uuid::new_v4().to_string(),
            shell: shell.to_string(),
            pty_pair,
            writer,
            reader,
        })
    }

    /// Resize the PTY
    pub fn resize(&self, rows: u16, cols: u16) -> Result<()> {
        self.pty_pair
            .master
            .resize(PtySize {
                rows,
                cols,
                pixel_width: 0,
                pixel_height: 0,
            })
            .map_err(|e| ShelldError::PtyError(e.to_string()))
    }

    /// Write data to the PTY (send to shell)
    pub fn write(&mut self, data: &[u8]) -> Result<()> {
        self.writer.write_all(data)?;
        self.writer.flush()?;
        Ok(())
    }

    /// Read available data from the PTY (receive from shell)
    pub fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        Ok(self.reader.read(buf)?)
    }
}

/// Manages multiple shell sessions
pub struct SessionManager {
    sessions: Arc<Mutex<HashMap<String, Session>>>,
    default_shell: String,
}

impl SessionManager {
    pub fn new(default_shell: String) -> Self {
        Self {
            sessions: Arc::new(Mutex::new(HashMap::new())),
            default_shell,
        }
    }

    /// Create a new session
    pub async fn create(&self, shell: Option<&str>) -> Result<String> {
        let shell = shell.unwrap_or(&self.default_shell);
        let session = Session::new(shell)?;
        let id = session.id.clone();

        let mut sessions = self.sessions.lock().await;
        sessions.insert(id.clone(), session);

        Ok(id)
    }

    /// Get a session by ID
    pub async fn get(&self, id: &str) -> Result<()> {
        let sessions = self.sessions.lock().await;
        if sessions.contains_key(id) {
            Ok(())
        } else {
            Err(ShelldError::SessionNotFound(id.to_string()))
        }
    }

    /// List all session IDs
    pub async fn list(&self) -> Vec<String> {
        let sessions = self.sessions.lock().await;
        sessions.keys().cloned().collect()
    }

    /// Delete a session
    pub async fn delete(&self, id: &str) -> Result<()> {
        let mut sessions = self.sessions.lock().await;
        sessions
            .remove(id)
            .ok_or_else(|| ShelldError::SessionNotFound(id.to_string()))?;
        Ok(())
    }

    /// Execute a command in a session
    pub async fn exec(&self, id: &str, command: &str) -> Result<String> {
        let mut sessions = self.sessions.lock().await;
        let session = sessions
            .get_mut(id)
            .ok_or_else(|| ShelldError::SessionNotFound(id.to_string()))?;

        // Send command with newline
        let cmd_with_newline = format!("{}\n", command);
        session.write(cmd_with_newline.as_bytes())?;

        // Read output (simplified - real implementation needs better handling)
        let mut output = Vec::new();
        let mut buf = [0u8; 4096];

        // Non-blocking read with timeout would go here
        // For now, just do a single read
        match session.read(&mut buf) {
            Ok(n) if n > 0 => output.extend_from_slice(&buf[..n]),
            _ => {}
        }

        Ok(String::from_utf8_lossy(&output).to_string())
    }
}
