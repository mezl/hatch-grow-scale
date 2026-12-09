"""Constants for the Hatch Grow (legacy Hatch Baby scale) integration."""

DOMAIN = "hatch_grow"

BASE_URL = "https://data.hatchbaby.com"
AUTH_HEADER = "X-HatchBaby-Auth"
USER_AGENT = "ha-hatch-grow/0.1"

LOGIN_PATH = "/public/v1/login"
EXTENDED_MEMBER_DATA_PATH = "/service/app/refresh/v1/extendedMemberData"
FETCH_SINCE_PATH = "/service/app/refresh/v3/fetch/{baby_id}/{since_ms}"

CONF_EMAIL = "email"
CONF_PASSWORD = "password"

# A baby scale updates a few times a day; 30 min polling is plenty.
DEFAULT_SCAN_INTERVAL = 1800
