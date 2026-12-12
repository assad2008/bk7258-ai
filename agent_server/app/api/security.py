"""Shared token checks for the device and admin APIs."""
from __future__ import annotations

import hmac

from ..core.settings import Settings


def token_ok(settings: Settings, token: str) -> bool:
    if not settings.require_device_token or not settings.device_tokens:
        return True
    return any(
        hmac.compare_digest(token.encode("utf-8"), expected.encode("utf-8"))
        for expected in settings.device_tokens
    )


def extract_token(query_token: str | None, authorization: str | None) -> str:
    if query_token:
        return query_token.strip()
    if authorization and authorization.lower().startswith("bearer "):
        return authorization[7:].strip()
    return ""
