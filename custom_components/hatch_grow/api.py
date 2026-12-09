"""Async client for the legacy Hatch Baby cloud (Hatch Grow scale).

See docs/API.md. Auth = POST /public/v1/login -> token, then send it in the
X-HatchBaby-Auth header. Read data from /service/app/refresh/... endpoints.
"""
from __future__ import annotations

import logging
from typing import Any

import aiohttp

from .const import (
    AUTH_HEADER,
    BASE_URL,
    EXTENDED_MEMBER_DATA_PATH,
    FETCH_SINCE_PATH,
    LOGIN_PATH,
    USER_AGENT,
)

_LOGGER = logging.getLogger(__name__)


class HatchAuthError(Exception):
    """Invalid credentials / token."""


class HatchApiError(Exception):
    """Non-auth API failure."""


class HatchGrowApi:
    """Minimal read-only client for the legacy Hatch Baby API."""

    def __init__(self, session: aiohttp.ClientSession, email: str, password: str) -> None:
        self._session = session
        self._email = email
        self._password = password
        self._token: str | None = None

    async def login(self) -> dict[str, Any]:
        """Authenticate and cache the token. Returns the member payload."""
        headers = {"Content-Type": "application/json", "User-Agent": USER_AGENT}
        body = {"email": self._email, "password": self._password}
        async with self._session.post(BASE_URL + LOGIN_PATH, json=body, headers=headers) as resp:
            data = await resp.json(content_type=None)
        if data.get("status") == "failure":
            raise HatchAuthError(data.get("message", "login failed"))
        payload = data.get("payload") or {}
        self._token = payload.get("token") or data.get("token")
        if not self._token:
            raise HatchAuthError("no token in login response")
        return payload

    async def _get(self, path: str) -> Any:
        if not self._token:
            await self.login()
        headers = {
            "Content-Type": "application/json",
            "User-Agent": USER_AGENT,
            AUTH_HEADER: self._token,
        }
        async with self._session.get(BASE_URL + path, headers=headers) as resp:
            if resp.status in (401, 403):
                # token likely expired -> one retry after re-login
                await self.login()
                headers[AUTH_HEADER] = self._token
                async with self._session.get(BASE_URL + path, headers=headers) as retry:
                    return await self._parse(retry)
            return await self._parse(resp)

    @staticmethod
    async def _parse(resp: aiohttp.ClientResponse) -> Any:
        data = await resp.json(content_type=None)
        if isinstance(data, dict) and data.get("status") == "failure":
            msg = data.get("message", "")
            if "login" in msg.lower() or resp.status in (401, 403):
                raise HatchAuthError(msg or "unauthorized")
            raise HatchApiError(msg or f"HTTP {resp.status}")
        return data.get("payload", data) if isinstance(data, dict) else data

    async def async_get_member_data(self) -> Any:
        """Member + babies + preferences."""
        return await self._get(EXTENDED_MEMBER_DATA_PATH)

    async def async_get_records_since(self, baby_id: str | int, since_ms: int = 0) -> Any:
        """All records (incl. weights) for a baby since an epoch-ms timestamp."""
        return await self._get(FETCH_SINCE_PATH.format(baby_id=baby_id, since_ms=since_ms))
