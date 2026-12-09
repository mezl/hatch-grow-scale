ARG BUILD_FROM
FROM ${BUILD_FROM}

# stdlib-only shim: just Python + tzdata (for zoneinfo). No pip installs.
RUN apk add --no-cache python3 tzdata

COPY hatch_shim.py /app/hatch_shim.py
COPY run.sh /run.sh
RUN chmod a+x /run.sh

CMD [ "/run.sh" ]
