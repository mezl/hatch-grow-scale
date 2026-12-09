"""Weight sensor(s) for Hatch Grow."""
from __future__ import annotations

from typing import Any

from homeassistant.components.sensor import (
    SensorDeviceClass,
    SensorEntity,
    SensorStateClass,
)
from homeassistant.config_entries import ConfigEntry
from homeassistant.const import UnitOfMass
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity import DeviceInfo
from homeassistant.helpers.update_coordinator import CoordinatorEntity
from homeassistant.helpers.entity_platform import AddEntitiesCallback

from .const import DOMAIN
from .coordinator import HatchGrowCoordinator


async def async_setup_entry(
    hass: HomeAssistant, entry: ConfigEntry, async_add_entities: AddEntitiesCallback
) -> None:
    coordinator: HatchGrowCoordinator = hass.data[DOMAIN][entry.entry_id]
    entities = [
        HatchBabyWeightSensor(coordinator, baby_id)
        for baby_id in (coordinator.data or {}).get("babies", {})
    ]
    async_add_entities(entities)


def _grams(record: dict | None) -> float | None:
    """Weight in grams from a Hatch Grow weigh-in record.

    Confirmed against the live API: the record's `weight` field is in **grams**
    (member unit system = metric; the Grow scale's native unit). Example record:
    {"weight": 400.0, "category": "Grow", "measurementTime": "2026-07-08 17:23:07"}
    """
    if not record:
        return None
    w = record.get("weight")
    return float(w) if isinstance(w, (int, float)) else None


class HatchBabyWeightSensor(CoordinatorEntity[HatchGrowCoordinator], SensorEntity):
    """Latest weigh-in for one baby, in kg."""

    _attr_has_entity_name = True
    _attr_device_class = SensorDeviceClass.WEIGHT
    _attr_state_class = SensorStateClass.MEASUREMENT
    _attr_native_unit_of_measurement = UnitOfMass.KILOGRAMS
    _attr_suggested_display_precision = 3
    _attr_icon = "mdi:scale-bathroom"

    def __init__(self, coordinator: HatchGrowCoordinator, baby_id: str) -> None:
        super().__init__(coordinator)
        self._baby_id = baby_id
        self._attr_unique_id = f"{DOMAIN}_{baby_id}_weight"
        self._attr_name = "Weight"
        self._attr_device_info = DeviceInfo(
            identifiers={(DOMAIN, str(baby_id))},
            manufacturer="Hatch Baby",
            model="Grow (Smart Changing Pad + Scale)",
            name=self._baby().get("name", f"Baby {baby_id}"),
        )

    def _baby(self) -> dict[str, Any]:
        return (self.coordinator.data or {}).get("babies", {}).get(self._baby_id, {})

    @property
    def native_value(self) -> float | None:
        grams = _grams(self._baby().get("latest_weight"))
        return round(grams / 1000.0, 4) if grams is not None else None

    @property
    def extra_state_attributes(self) -> dict[str, Any]:
        baby = self._baby()
        rec = baby.get("latest_weight") or {}
        return {
            "baby_id": baby.get("id"),
            "readings_seen": baby.get("count"),
            "measured_at": rec.get("measurementTime"),
            "source": rec.get("category"),  # "Grow" (scale) vs manual
            "manual_entry": rec.get("manualEntry"),
            "weight_grams": rec.get("weight"),
            "record_id": rec.get("id"),
        }
