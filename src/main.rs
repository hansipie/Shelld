mod api;
mod config;
mod error;
mod session;

use crate::config::Config;
use crate::session::SessionManager;
use std::sync::Arc;
use tracing::info;
use tracing_subscriber::EnvFilter;

#[tokio::main]
async fn main() -> anyhow::Result<()> {
    // Initialize logging
    tracing_subscriber::fmt()
        .with_env_filter(EnvFilter::from_default_env().add_directive("shelld=info".parse()?))
        .init();

    let config = Config::from_args();

    info!("Starting shelld daemon");
    info!("Default shell: {}", config.default_shell);

    // Create session manager
    let session_manager = Arc::new(SessionManager::new(config.default_shell.clone()));

    // Create API router
    let app = api::create_router(session_manager);

    // Start server
    if let Some(tcp_addr) = config.tcp_addr {
        info!("Listening on TCP: {}", tcp_addr);
        let listener = tokio::net::TcpListener::bind(&tcp_addr).await?;
        axum::serve(listener, app).await?;
    } else {
        // For now, fall back to TCP on localhost
        // TODO: Implement Unix socket listener
        let addr = "127.0.0.1:9000";
        info!("Listening on TCP: {} (Unix socket not yet implemented)", addr);
        let listener = tokio::net::TcpListener::bind(addr).await?;
        axum::serve(listener, app).await?;
    }

    Ok(())
}
