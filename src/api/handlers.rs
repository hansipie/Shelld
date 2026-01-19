use crate::error::ShelldError;
use crate::session::SessionManager;
use axum::{
    extract::{Path, State},
    http::StatusCode,
    response::IntoResponse,
    Json,
};
use serde::{Deserialize, Serialize};
use std::sync::Arc;

// Request/Response types

#[derive(Deserialize)]
pub struct CreateSessionRequest {
    pub shell: Option<String>,
}

#[derive(Serialize)]
pub struct CreateSessionResponse {
    pub session_id: String,
}

#[derive(Deserialize)]
pub struct ExecRequest {
    pub command: String,
    pub timeout_ms: Option<u64>,
}

#[derive(Serialize)]
pub struct ExecResponse {
    pub session_id: String,
    pub output: String,
}

#[derive(Serialize)]
pub struct SessionListResponse {
    pub sessions: Vec<String>,
}

#[derive(Deserialize)]
pub struct ResizeRequest {
    pub rows: u16,
    pub cols: u16,
}

#[derive(Serialize)]
pub struct ErrorResponse {
    pub error: String,
}

// Error handling

impl IntoResponse for ShelldError {
    fn into_response(self) -> axum::response::Response {
        let (status, message) = match &self {
            ShelldError::SessionNotFound(_) => (StatusCode::NOT_FOUND, self.to_string()),
            ShelldError::SessionAlreadyExists(_) => (StatusCode::CONFLICT, self.to_string()),
            ShelldError::Timeout => (StatusCode::REQUEST_TIMEOUT, self.to_string()),
            _ => (StatusCode::INTERNAL_SERVER_ERROR, self.to_string()),
        };

        (status, Json(ErrorResponse { error: message })).into_response()
    }
}

// Handlers

pub async fn health() -> &'static str {
    "OK"
}

pub async fn list_sessions(
    State(manager): State<Arc<SessionManager>>,
) -> Json<SessionListResponse> {
    let sessions = manager.list().await;
    Json(SessionListResponse { sessions })
}

pub async fn create_session(
    State(manager): State<Arc<SessionManager>>,
    Json(req): Json<CreateSessionRequest>,
) -> Result<(StatusCode, Json<CreateSessionResponse>), ShelldError> {
    let session_id = manager.create(req.shell.as_deref()).await?;
    Ok((
        StatusCode::CREATED,
        Json(CreateSessionResponse { session_id }),
    ))
}

pub async fn get_session(
    State(manager): State<Arc<SessionManager>>,
    Path(id): Path<String>,
) -> Result<StatusCode, ShelldError> {
    manager.get(&id).await?;
    Ok(StatusCode::OK)
}

pub async fn delete_session(
    State(manager): State<Arc<SessionManager>>,
    Path(id): Path<String>,
) -> Result<StatusCode, ShelldError> {
    manager.delete(&id).await?;
    Ok(StatusCode::NO_CONTENT)
}

pub async fn exec_command(
    State(manager): State<Arc<SessionManager>>,
    Path(id): Path<String>,
    Json(req): Json<ExecRequest>,
) -> Result<Json<ExecResponse>, ShelldError> {
    let output = manager.exec(&id, &req.command).await?;
    Ok(Json(ExecResponse {
        session_id: id,
        output,
    }))
}

pub async fn resize_session(
    State(_manager): State<Arc<SessionManager>>,
    Path(_id): Path<String>,
    Json(_req): Json<ResizeRequest>,
) -> Result<StatusCode, ShelldError> {
    // TODO: Implement resize
    Ok(StatusCode::OK)
}
