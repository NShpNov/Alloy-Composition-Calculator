"""Load the C++ backend built by CMake."""

import importlib
import sysconfig
from pathlib import Path


_native = None


def require_native():
    global _native
    if _native is not None:
        return _native

    try:
        _native = importlib.import_module("logic._alloy_native")
        return _native
    except ImportError as error:
        module_files = sorted(
            path.name for path in Path(__file__).parent.glob("_alloy_native*")
        )
        if module_files:
            detail = (
                f"Found {module_files}, but Python {sysconfig.get_python_version()} "
                f"expects extension suffix {sysconfig.get_config_var('EXT_SUFFIX')!r}. "
                "Configure CMake with the same Python executable used to run launch.py."
            )
        else:
            detail = (
                "The extension file is missing from the logic directory. "
                "Build the _alloy_native CMake target."
            )
        raise ImportError(
            f"The C++ calculation module could not be loaded. {detail} "
            f"Original import error: {error}"
        ) from error


def recipe_ranges(components):
    return require_native().recipe_ranges(components)


def get_components(alloys, alloy_name):
    return require_native().get_components(alloys, alloy_name)


def calculate_alloy(alloys, alloy_name, amount, priorities, absolute_limits=None):
    return require_native().calculate_alloy(
        alloys, alloy_name, amount, priorities, absolute_limits
    )


def calculate_max_composition_amount(
    alloys,
    alloy_name,
    absolute_limits,
    batch_limits,
    minimum_amount=None,
    return_usage=False,
    priorities=None,
):
    return require_native().calculate_max_composition_amount(
        alloys,
        alloy_name,
        absolute_limits,
        batch_limits,
        minimum_amount,
        return_usage,
        priorities,
    )


def expand_batch_usage(usage):
    return require_native().expand_batch_usage(usage)


def pack_batches_into_crucibles(batch_inventory, percentages, capacity=4608):
    return require_native().pack_batches_into_crucibles(
        batch_inventory, percentages, capacity
    )
