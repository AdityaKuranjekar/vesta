# sdk/python/vesta/errors.py: Vesta client exception hierarchy
# SPEC: spec.md#client-wire-protocol-v1

from __future__ import annotations

from typing import Any


class VestaError(Exception):
    pass


class VestaConnectionError(VestaError):
    pass


class ProtocolError(VestaError):
    pass


class ServerError(VestaError):
    def __init__(
        self,
        status: str,
        message: str = "",
        *,
        current_version: int | None = None,
        payload: dict[str, Any] | None = None,
    ) -> None:
        self.status = status
        self.message = message
        self.current_version = current_version
        self.payload = payload if payload is not None else {}
        detail = f"{status}: {message}" if message else status
        super().__init__(detail)


class FrameTooLargeError(ServerError):
    pass


class BadFrameError(ServerError):
    pass


class UnsupportedVersionError(ServerError):
    pass


class UnauthenticatedError(ServerError):
    pass


class InvalidArgumentError(ServerError):
    pass


class NotFoundError(ServerError):
    pass


class AlreadyExistsError(ServerError):
    pass


class VersionConflictError(ServerError):
    pass


class OpIdReusedError(ServerError):
    pass


class LimitExceededError(ServerError):
    pass


class BusyError(ServerError):
    pass


class UnavailableError(ServerError):
    pass


class OutcomeUnknown(ServerError):
    def __init__(
        self,
        message: str = "mutation outcome is unknown",
        *,
        operation_id: str | None = None,
        payload: dict[str, Any] | None = None,
    ) -> None:
        self.operation_id = operation_id
        super().__init__("OUTCOME_UNKNOWN", message, payload=payload)


ERROR_STATUS_MAP: dict[str, type[ServerError]] = {
    "FRAME_TOO_LARGE": FrameTooLargeError,
    "BAD_FRAME": BadFrameError,
    "UNSUPPORTED_VERSION": UnsupportedVersionError,
    "UNAUTHENTICATED": UnauthenticatedError,
    "INVALID_ARGUMENT": InvalidArgumentError,
    "NOT_FOUND": NotFoundError,
    "ALREADY_EXISTS": AlreadyExistsError,
    "VERSION_CONFLICT": VersionConflictError,
    "OP_ID_REUSED": OpIdReusedError,
    "LIMIT_EXCEEDED": LimitExceededError,
    "BUSY": BusyError,
    "UNAVAILABLE": UnavailableError,
}


def error_from_response(
    status: str,
    payload: dict[str, Any],
    *,
    current_version: int | None = None,
    operation_id: str | None = None,
) -> ServerError:
    raw_msg = payload.get("message", "")
    message = raw_msg if isinstance(raw_msg, str) else str(raw_msg)
    if status == "OUTCOME_UNKNOWN":
        return OutcomeUnknown(
            message or "mutation outcome is unknown",
            operation_id=operation_id,
            payload=payload,
        )
    exc_cls = ERROR_STATUS_MAP.get(status, ServerError)
    return exc_cls(
        status,
        message,
        current_version=current_version,
        payload=payload,
    )
