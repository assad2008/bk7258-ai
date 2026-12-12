"""FastAPI dependencies shared by the routers."""
from __future__ import annotations

import hmac

from fastapi import Header, HTTPException, Query, Request

from ..core.settings import Settings
from ..core.store import SessionStore
from .security import extract_token, token_ok


def get_settings(request: Request) -> Settings:
    return request.app.state.settings


def get_store(request: Request) -> SessionStore:
    return request.app.state.store


async def require_device_http(
    request: Request,
    authorization: str | None = Header(default=None),
    token: str | None = Query(default=None),
) -> None:
    settings = request.app.state.settings
    if not token_ok(settings, extract_token(token, authorization)):
        raise HTTPException(status_code=401, detail="invalid device token")


async def require_admin(
    request: Request,
    x_admin_token: str | None = Header(default=None),
) -> None:
    settings = request.app.state.settings
    if not settings.admin_token:
        raise HTTPException(status_code=403, detail="admin API is disabled")
    if not x_admin_token or not hmac.compare_digest(
        x_admin_token.encode("utf-8"), settings.admin_token.encode("utf-8")
    ):
        raise HTTPException(status_code=401, detail="invalid admin token")
