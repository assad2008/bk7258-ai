"""WebSocket audio endpoint for the device."""
from __future__ import annotations

from fastapi import APIRouter, WebSocket

from ...services.pipeline import ConnectionSession
from ..security import extract_token, token_ok

router = APIRouter()


@router.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket):
    settings = websocket.app.state.settings
    token = extract_token(
        websocket.query_params.get("token"),
        websocket.headers.get("authorization"),
    )
    if not token_ok(settings, token):
        await websocket.close(code=1008, reason="invalid token")
        return

    await websocket.accept()
    app = websocket.app
    app.state.active_sessions = getattr(app.state, "active_sessions", 0) + 1
    client = websocket.client
    device_id = f"{client.host}:{client.port}" if client else "unknown"
    session = ConnectionSession(
        websocket=websocket,
        pipeline=app.state.pipeline,
        device_id=device_id,
    )
    try:
        await session.run()
    finally:
        app.state.active_sessions = max(0, getattr(app.state, "active_sessions", 0) - 1)
