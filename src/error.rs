use thiserror::Error;

#[derive(Error, Debug)]
pub enum ShelldError {
    #[error("Session not found: {0}")]
    SessionNotFound(String),

    #[error("Session already exists: {0}")]
    SessionAlreadyExists(String),

    #[error("PTY error: {0}")]
    PtyError(String),

    #[error("Command execution failed: {0}")]
    ExecutionError(String),

    #[error("Timeout exceeded")]
    Timeout,

    #[error("IO error: {0}")]
    Io(#[from] std::io::Error),

    #[error("Serialization error: {0}")]
    Serialization(#[from] serde_json::Error),
}

pub type Result<T> = std::result::Result<T, ShelldError>;
