"""Load the selected firmware configuration before SDK BuildLibrary runs.

Supports both in-repository platform checkouts and standalone portable
epd-app-sdk bundles (with include/, firmware/, tools/ and external SIFLI_SDK).
"""
import importlib.util
import os
from pathlib import Path
import sys

from i18n import configure_module, without_platform_tables


def _resolve_sdk_root(repo):
    env_sdk = os.environ.get('SIFLI_SDK')
    if env_sdk and Path(env_sdk).is_dir():
        return Path(env_sdk).resolve()
    embedded = Path(repo).resolve() / 'SiFli-SDK'
    if embedded.is_dir():
        return embedded
    return None


def _portable_include_paths(sdk_bundle, firmware, original_paths, rtt_root):
    """Map rtua include paths into a standalone epd-app-sdk bundle + SIFLI_SDK."""
    sdk_bundle = Path(sdk_bundle).resolve()
    firmware = Path(firmware).resolve()
    include_root = sdk_bundle / 'include'
    sifli_sdk = _resolve_sdk_root(sdk_bundle)
    result = [str(firmware)]
    # Add portable mirrored platform include directories first.
    for sub in ('src', 'src/platform', 'src/services', 'src/services/net',
                'src/ui', 'src/ui/platform', 'src/ui/apps',
                'components/compute/include', 'boards/sf32lb57-epd-gyd7n6'):
        candidate = include_root / sub
        if candidate.is_dir():
            result.append(str(candidate))
    raw = original_paths(str(firmware), rtt_root)
    allowed_roots = tuple(
        str(Path(p).resolve()).replace('\\', '/').lower()
        for p in (firmware, rtt_root, sdk_bundle, sifli_sdk)
        if p is not None
    )
    for item in raw:
        norm = item.replace('\\', '/')
        if sifli_sdk is not None and '/sifli-sdk/' in norm.lower():
            idx = norm.lower().index('/sifli-sdk/') + len('/sifli-sdk/')
            mapped = sifli_sdk / norm[idx:]
            if mapped.is_dir():
                result.append(str(mapped))
                continue
        if sifli_sdk is not None and '/sifli_sdk/' in norm.lower():
            idx = norm.lower().index('/sifli_sdk/') + len('/sifli_sdk/')
            mapped = sifli_sdk / norm[idx:]
            if mapped.is_dir():
                result.append(str(mapped))
                continue
        candidate_path = Path(item)
        if candidate_path.is_dir():
            resolved_norm = str(candidate_path.resolve()).replace('\\', '/').lower()
            if any(resolved_norm == root or resolved_norm.startswith(root + '/') for root in allowed_roots):
                result.append(item)
    return without_platform_tables(list(dict.fromkeys(result)))


def configure(repo, firmware, module_dir=None):
    repo, firmware = Path(repo).resolve(), Path(firmware).resolve()
    for name in ('rtconfig.h', 'rtua.py'):
        if not (firmware / name).is_file():
            raise ValueError('Build the platform first: missing ' + str(firmware / name))
    spec = importlib.util.spec_from_file_location('rtua', firmware / 'rtua.py')
    configuration = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(configuration)
    portable = (repo / 'include').is_dir() and not (repo / 'project').is_dir()
    if module_dir is not None:
        if portable:
            original_paths = configuration.GetCPPPATH
            original_defines = configuration.GetCPPDEFINES
            generated = Path(module_dir).resolve() / 'output/i18n'

            def paths(bsp_root, rtt_root):
                return [str(generated)] + _portable_include_paths(repo, firmware, original_paths, rtt_root)

            def defines():
                return [item for item in (original_defines() or [])
                        if (item[0] if isinstance(item, (tuple, list)) else item.split('=')[0]) != 'DEFAULT_LANG']

            configuration.GetCPPPATH = paths
            configuration.GetCPPDEFINES = defines
        else:
            configure_module(configuration, repo, firmware, module_dir)
    else:
        original_paths = configuration.GetCPPPATH
        if portable:
            configuration.GetCPPPATH = lambda bsp_root, rtt_root: _portable_include_paths(
                repo, firmware, original_paths, rtt_root)
        else:
            def paths(bsp_root, rtt_root):
                result = [str(firmware)] + original_paths(str(repo / 'project'), rtt_root)
                result += [str(repo / 'SiFli-SDK' / path.replace('\\', '/').split('/sifli_sdk/', 1)[1])
                           for path in result if '/sifli_sdk/' in path.replace('\\', '/')]
                return without_platform_tables(result)

            configuration.GetCPPPATH = paths
    sys.modules['rtua'] = configuration
