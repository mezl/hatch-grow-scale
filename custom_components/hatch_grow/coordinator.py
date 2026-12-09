"""Data update coordinator for Hatch Grow.

Weigh-in records are NOT in extendedMemberData; they come from
GET /service/app/refresh/v3/fetch/<babyId>/0  ->  payload.weights[] where each
record looks like:
    {"babysId":..., "category":"Grow", "measurementTime":"YYYY-MM-DD HH:MM:SS",
     "manualEntry":false, "deleted":false, "weight":400.0, "id":...}
`weight` is in **grams** (member unit system = metric; Grow scale native unit).
"""
from __future__ import annotations

import logging
from datetime import timedelta
from typing import Any

from homeassistant.core import HomeAssistant
from homeassistant.exceptions import ConfigEntryAuthFailed
from homeassistant.helpers.update_coordinator import DataUpdateCoordinator, UpdateFailed

from .api import HatchApiError, HatchAuthError, HatchGrowApi
from .const import DEFAULT_SCAN_INTERVAL, DOMAIN

_LOGGER = logging.getLogger(__name__)


def _sort_key(rec: dict) -> str:
    return rec.get("measurementTime") or rec.get("createDate") or ""


class HatchGrowCoordinator(DataUpdateCoordinator):
    """Polls the Hatch cloud for baby weight data."""

    def __init__(self, hass: HomeAssistant, api: HatchGrowApi) -> None:
        super().__init__(
            hass,
            _LOGGER,
            name=DOMAIN,
            update_interval=timedelta(seconds=DEFAULT_SCAN_INTERVAL),
        )
        self.api = api

    async def _async_update_data(self) -> dict[str, Any]:
        try:
            member = await self.api.async_get_member_data()
            container = member.get("member", member) if isinstance(member, dict) else {}
            babies = (
                container.get("babies")
                or (member.get("babies") if isinstance(member, dict) else [])
                or []
            )

            babies_out: dict[str, Any] = {}
            for baby in babies:
                bid = baby.get("id")
                weights: list[dict] = []
                try:
                    records = await self.api.async_get_records_since(bid, 0)
                    if isinstance(records, dict):
                        # ignore deleted and spurious zero-weight (e.g. a 0 g
                        # "Manual" placeholder that can be future-dated)
                        weights = [
                            w
                            for w in (records.get("weights") or [])
                            if not w.get("deleted") and (w.get("weight") or 0) > 0
                        ]
                except HatchApiError as err:
                    _LOGGER.debug("records fetch failed for baby %s: %s", bid, err)

                latest = max(weights, key=_sort_key) if weights else None
                babies_out[str(bid)] = {
                    "id": bid,
                    "name": baby.get("firstName") or f"Baby {bid}",
                    "latest_weight": latest,
                    "count": len(weights),
                }
            return {"babies": babies_out}
        except HatchAuthError as err:
            raise ConfigEntryAuthFailed(str(err)) from err
        except HatchApiError as err:
            raise UpdateFailed(str(err)) from err
