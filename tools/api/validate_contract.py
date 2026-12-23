#!/usr/bin/env python3
"""Valide le contrat de l'API de pilotage EXO v1.

Le script lit le contrat OpenAPI et les exemples JSON figés :

- docs/architecture/api-v1-openapi.yaml (ou --openapi)
- tests/contracts/api-v1/*.json (ou --examples-dir)

Il vérifie :
- la structure du document OpenAPI 3.1, ses références et ses exemples ;
- chaque exemple HTTP : opération, sécurité, paramètres, corps, réponse et
  schéma, y compris les champs obligatoires ;
- chaque exemple WebSocket : messages client et serveur, snapshot, trames
  binaires, codes de fermeture et couverture du catalogue ;
- la couverture : chaque opération HTTP et chaque événement du contrat
  WebSocket a au moins un exemple.

Il ne lance aucun service et n'écrit aucun fichier.
Code de sortie : 0 si le contrat est valide, 1 sinon, 2 si une dépendance
Python manque.
"""

from __future__ import annotations

import argparse
import copy
import datetime as _dt
import json
import re
import sys
from pathlib import Path

try:
    import jsonschema
    import yaml
    from jsonschema import Draft202012Validator, FormatChecker
except ImportError as exc:  # pragma: no cover - dépend de l'environnement
    print(f"ERREUR: dépendance Python manquante : {exc}", file=sys.stderr)
    sys.exit(2)

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_OPENAPI = REPO_ROOT / "docs" / "architecture" / "api-v1-openapi.yaml"
DEFAULT_EXAMPLES = REPO_ROOT / "tests" / "contracts" / "api-v1"

CONTRACT = "api-v1"
CONTRACT_VERSION = 1
HTTP_METHODS = ("get", "put", "post", "delete", "options", "head", "patch", "trace")
ROLES = {"none", "lecture", "pilotage", "administration"}
ID_RE = re.compile(r"^[A-Z][A-Z0-9]*(?:-[A-Z0-9]+)+$")
PATH_VAR_RE = re.compile(r"\{([^{}]+)\}")

# Règle unique du contrat : statut HTTP -> codes d'erreur autorisés.
ALLOWED_ERROR_CODES_BY_STATUS = {
    401: {"unauthorized", "pairing_failed"},
    403: {"forbidden", "camera_private", "panel_required"},
    404: {"not_found"},
    409: {"device_busy", "version_conflict", "idempotency_conflict", "conflict"},
    413: {"payload_too_large"},
    422: {"validation_failed", "capability_not_supported", "confirmation_required"},
    429: {"rate_limited", "pairing_failed", "stream_limit_reached", "session_limit_reached"},
    503: {"device_offline", "subsystem_unavailable"},
    500: {"internal_error"},
}


# ────────────────────────────────────────────────────────────────
#  Chargement YAML proche de YAML 1.2 (OpenAPI 3.1)
# ────────────────────────────────────────────────────────────────


class Yaml12Loader(yaml.SafeLoader):
    """Chargeur YAML 1.2 : seuls true/false sont des booléens ; dates en texte."""


_yaml12_resolvers = {}
for _first, _resolvers in yaml.SafeLoader.yaml_implicit_resolvers.items():
    _kept = [
        (tag, regexp)
        for tag, regexp in _resolvers
        if tag not in ("tag:yaml.org,2002:bool", "tag:yaml.org,2002:timestamp")
    ]
    if _kept:
        _yaml12_resolvers[_first] = _kept
Yaml12Loader.yaml_implicit_resolvers = _yaml12_resolvers
Yaml12Loader.add_implicit_resolver(
    "tag:yaml.org,2002:bool",
    re.compile(r"^(?:true|True|TRUE|false|False|FALSE)$"),
    list("tTfF"),
)


# ────────────────────────────────────────────────────────────────
#  Outils communs
# ────────────────────────────────────────────────────────────────


FORMAT_CHECKER = FormatChecker()


@FORMAT_CHECKER.checks("date-time", raises=ValueError)
def _check_date_time(value):
    if not isinstance(value, str):
        return True
    _dt.datetime.fromisoformat(value.replace("Z", "+00:00"))
    return True


@FORMAT_CHECKER.checks("date", raises=ValueError)
def _check_date(value):
    if not isinstance(value, str):
        return True
    _dt.date.fromisoformat(value)
    return True


def resolve_pointer(doc, pointer):
    """Résout un pointeur JSON local '#/...' dans le document."""
    if not isinstance(pointer, str) or not pointer.startswith("#/"):
        raise KeyError(f"référence non locale ou invalide : {pointer!r}")
    node = doc
    for raw in pointer[2:].split("/"):
        part = raw.replace("~1", "/").replace("~0", "~")
        if isinstance(node, list):
            try:
                node = node[int(part)]
            except (ValueError, IndexError) as exc:
                raise KeyError(f"chemin absent : {pointer}") from exc
        elif isinstance(node, dict) and part in node:
            node = node[part]
        else:
            raise KeyError(f"chemin absent : {pointer}")
    return node


def inline_refs(doc, node, stack=()):
    """Remplace les $ref locaux par leur cible pour jsonschema."""
    if isinstance(node, list):
        return [inline_refs(doc, item, stack) for item in node]
    if not isinstance(node, dict):
        return node
    if "$ref" in node:
        ref = node["$ref"]
        if ref in stack:
            raise ValueError(f"référence cyclique : {ref}")
        target = resolve_pointer(doc, ref)
        merged = inline_refs(doc, copy.deepcopy(target), stack + (ref,))
        if isinstance(merged, dict):
            for key, value in node.items():
                if key != "$ref":
                    merged[key] = inline_refs(doc, value, stack)
        return merged
    return {key: inline_refs(doc, value, stack) for key, value in node.items()}


def schema_errors(doc, schema, value, context):
    """Valide une valeur JSON contre un schéma (références incluses)."""
    try:
        inlined = inline_refs(doc, schema)
        validator = Draft202012Validator(inlined, format_checker=FORMAT_CHECKER)
        problems = sorted(
            validator.iter_errors(value), key=lambda err: list(err.absolute_path)
        )
    except Exception as exc:  # référence cassée, schéma invalide
        return [f"{context}: schéma inutilisable : {exc}"]
    messages = []
    for problem in problems:
        where = ".".join(str(part) for part in problem.absolute_path) or "(racine)"
        messages.append(f"{context}: {where}: {problem.message}")
    return messages


def coerce_param(value, schema):
    """Convertit une valeur texte de paramètre HTTP vers son type de schéma."""
    if not isinstance(value, str) or not isinstance(schema, dict):
        return value
    kind = schema.get("type")
    if kind == "boolean" and value in ("true", "false"):
        return value == "true"
    if kind == "integer":
        try:
            return int(value)
        except ValueError:
            return value
    if kind == "number":
        try:
            return float(value)
        except ValueError:
            return value
    return value


def param_schema(doc, param):
    schema = param.get("schema", {})
    if isinstance(schema, dict) and "$ref" in schema:
        try:
            return resolve_pointer(doc, schema["$ref"])
        except KeyError:
            return schema
    return schema


def obj(required, properties=None, additional=False, **extra):
    schema = {
        "type": "object",
        "required": list(required),
        "properties": properties or {},
        "additionalProperties": additional,
    }
    schema.update(extra)
    return schema


def arr(items, **extra):
    schema = {"type": "array", "items": items}
    schema.update(extra)
    return schema


def ref(name):
    return {"$ref": f"#/components/schemas/{name}"}


def enum(*values):
    return {"type": "string", "enum": list(values)}


def dt():
    return {"type": "string", "format": "date-time"}


# ────────────────────────────────────────────────────────────────
#  Validation OpenAPI
# ────────────────────────────────────────────────────────────────


def walk_refs(doc, node, path, problems):
    if isinstance(node, dict):
        ref_value = node.get("$ref")
        if isinstance(ref_value, str):
            try:
                resolve_pointer(doc, ref_value)
            except KeyError as exc:
                problems.append(f"{path}: $ref invalide ({exc})")
        for key, value in node.items():
            walk_refs(doc, value, f"{path}/{key}", problems)
    elif isinstance(node, list):
        for index, value in enumerate(node):
            walk_refs(doc, value, f"{path}/{index}", problems)


SCHEMA_CHILD_KEYS = ("items", "not", "additionalProperties", "contains", "propertyNames")
SCHEMA_MAP_KEYS = ("properties", "patternProperties", "$defs", "definitions")
SCHEMA_LIST_KEYS = ("allOf", "anyOf", "oneOf", "prefixItems")


def iter_schema_nodes(schema, where=""):
    if not isinstance(schema, dict):
        return
    yield where, schema
    for key in SCHEMA_CHILD_KEYS:
        child = schema.get(key)
        if isinstance(child, dict):
            yield from iter_schema_nodes(child, f"{where}.{key}")
    for key in SCHEMA_MAP_KEYS:
        children = schema.get(key)
        if isinstance(children, dict):
            for name, child in children.items():
                if isinstance(child, dict):
                    yield from iter_schema_nodes(child, f"{where}.{key}.{name}")
    for key in SCHEMA_LIST_KEYS:
        children = schema.get(key)
        if isinstance(children, list):
            for index, child in enumerate(children):
                if isinstance(child, dict):
                    yield from iter_schema_nodes(child, f"{where}.{key}[{index}]")


def has_bearer(security):
    return isinstance(security, list) and any(
        isinstance(item, dict) and "bearerAuth" in item for item in security
    )


def validate_openapi(doc):
    """Valide le document OpenAPI et renvoie (erreurs, index, stats)."""
    problems = []

    def err(message):
        problems.append(message)

    if not isinstance(doc, dict):
        return ["OpenAPI: la racine doit être un objet YAML"], {}, 0, 0
    if not str(doc.get("openapi", "")).startswith("3.1"):
        err("OpenAPI: la version doit être 3.1.x")
    info = doc.get("info")
    if not isinstance(info, dict):
        err("OpenAPI: info manquant")
    else:
        for key in ("title", "version"):
            if not isinstance(info.get(key), str) or not info[key].strip():
                err(f"OpenAPI: info.{key} manquant")
    paths = doc.get("paths")
    if not isinstance(paths, dict) or not paths:
        err("OpenAPI: paths manquant ou vide")
        paths = {}
    components = doc.get("components")
    schemas = components.get("schemas") if isinstance(components, dict) else None
    if not isinstance(schemas, dict) or not schemas:
        err("OpenAPI: components.schemas manquant ou vide")
        schemas = {}
    walk_refs(doc, doc, "#", problems)

    ops = {}
    operation_ids = {}
    global_security = doc.get("security", [])

    for path, item in paths.items():
        if not isinstance(path, str) or not path.startswith("/"):
            err(f"OpenAPI: chemin invalide {path!r}")
            continue
        if not isinstance(item, dict):
            err(f"OpenAPI: chemin {path}: objet attendu")
            continue
        template_vars = set(PATH_VAR_RE.findall(path))
        path_level_params = item.get("parameters", [])
        if not isinstance(path_level_params, list):
            err(f"OpenAPI: {path}: parameters doit être une liste")
            path_level_params = []
        for method, op in item.items():
            if method.lower() not in HTTP_METHODS:
                if method not in ("parameters", "summary", "description", "servers"):
                    err(f"OpenAPI: {path}: clé inconnue {method!r}")
                continue
            ctx = f"OpenAPI: {method.upper()} {path}"
            if not isinstance(op, dict):
                err(f"{ctx}: opération invalide")
                continue
            op_id = op.get("operationId")
            if not isinstance(op_id, str) or not op_id:
                err(f"{ctx}: operationId manquant")
            elif op_id in operation_ids:
                err(f"{ctx}: operationId en double {op_id!r}")
            else:
                operation_ids[op_id] = (method.upper(), path)

            role = op.get("x-required-role")
            if role not in ROLES:
                err(f"{ctx}: x-required-role manquant ou invalide ({role!r})")
            security = op["security"] if "security" in op else global_security
            if role == "none":
                if security != []:
                    err(f"{ctx}: x-required-role none exige security: []")
            elif role in ROLES and not has_bearer(security):
                err(f"{ctx}: jeton bearerAuth requis pour le rôle {role}")

            params = {}
            raw_parameters = list(path_level_params)
            if "parameters" in op:
                if isinstance(op["parameters"], list):
                    raw_parameters.extend(op["parameters"])
                else:
                    err(f"{ctx}: parameters doit être une liste")
            for raw in raw_parameters:
                try:
                    if isinstance(raw, dict) and "$ref" in raw:
                        param = resolve_pointer(doc, raw["$ref"])
                    else:
                        param = raw
                except KeyError as exc:
                    err(f"{ctx}: paramètre $ref invalide ({exc})")
                    continue
                if not isinstance(param, dict):
                    err(f"{ctx}: paramètre invalide")
                    continue
                name, location = param.get("name"), param.get("in")
                if not isinstance(name, str) or not name:
                    err(f"{ctx}: paramètre sans name")
                    continue
                if location not in ("path", "query", "header", "cookie"):
                    err(f"{ctx}: paramètre {name}: in invalide ({location!r})")
                    continue
                if location == "path" and param.get("required") is not True:
                    err(f"{ctx}: paramètre de chemin {name} doit être required: true")
                if not isinstance(param.get("schema"), dict):
                    err(f"{ctx}: paramètre {name}: schema manquant")
                params[(location, name)] = param
            declared_path = {name for (location, name) in params if location == "path"}
            if declared_path != template_vars:
                err(
                    f"{ctx}: paramètres de chemin déclarés {sorted(declared_path)} "
                    f"!= variables {sorted(template_vars)}"
                )

            responses = op.get("responses")
            if not isinstance(responses, dict) or not responses:
                err(f"{ctx}: responses manquant ou vide")
                responses = {}
            status_list = []
            for raw_status, raw_response in responses.items():
                status_str = str(raw_status)
                if status_str != "default" and not re.fullmatch(r"[1-5][0-9]{2}", status_str):
                    err(f"{ctx}: statut de réponse invalide {raw_status!r}")
                    continue
                status_list.append(status_str)
                if status_str == "400":
                    err(f"{ctx}: le statut 400 est interdit (utiliser 422 validation_failed)")
                try:
                    if isinstance(raw_response, dict) and "$ref" in raw_response:
                        response = resolve_pointer(doc, raw_response["$ref"])
                    else:
                        response = raw_response
                except KeyError as exc:
                    err(f"{ctx}: réponse {status_str}: $ref invalide ({exc})")
                    continue
                if not isinstance(response, dict):
                    err(f"{ctx}: réponse {status_str}: objet attendu")
                    continue
                if not isinstance(response.get("description"), str) or not response["description"].strip():
                    err(f"{ctx}: réponse {status_str}: description manquante")
                content = response.get("content")
                if content is not None:
                    if not isinstance(content, dict):
                        err(f"{ctx}: réponse {status_str}: content invalide")
                    else:
                        for media_type, media in content.items():
                            if not isinstance(media, dict) or not isinstance(media.get("schema"), dict):
                                err(f"{ctx}: réponse {status_str} {media_type}: schema manquant")
            if not any(re.fullmatch(r"2[0-9]{2}", status) for status in status_list):
                err(f"{ctx}: aucune réponse 2xx déclarée")

            request_body = op.get("requestBody")
            if request_body is not None:
                try:
                    if isinstance(request_body, dict) and "$ref" in request_body:
                        request_body = resolve_pointer(doc, request_body["$ref"])
                except KeyError as exc:
                    err(f"{ctx}: requestBody $ref invalide ({exc})")
                    request_body = None
                if request_body is not None:
                    if not isinstance(request_body, dict):
                        err(f"{ctx}: requestBody invalide")
                    else:
                        content = request_body.get("content")
                        if not isinstance(content, dict) or not content:
                            err(f"{ctx}: requestBody sans content")
                        else:
                            for media_type, media in content.items():
                                if not isinstance(media, dict) or not isinstance(media.get("schema"), dict):
                                    err(f"{ctx}: requestBody {media_type}: schema manquant")

            ops[(method.upper(), path)] = {
                "op": op,
                "params": params,
                "path": path,
                "method": method.upper(),
                "role": role,
                "responses": responses,
                "path_vars": template_vars,
            }

    example_count = 0
    for name, schema in schemas.items():
        if not isinstance(schema, dict):
            err(f"OpenAPI: schéma {name} invalide")
            continue
        for where, node in iter_schema_nodes(schema, name):
            if "example" in node:
                example_count += 1
                problems.extend(
                    schema_errors(doc, node, node["example"], f"OpenAPI: exemple de {where}")
                )

    return problems, ops, example_count, len(schemas)


# ────────────────────────────────────────────────────────────────
#  Validation des exemples HTTP
# ────────────────────────────────────────────────────────────────


def validate_http_example(doc, ops, example, ctx, errors):
    if not isinstance(example, dict):
        errors.append(f"{ctx}: objet attendu")
        return None
    unknown = set(example) - {"id", "description", "request", "response"}
    if unknown:
        errors.append(f"{ctx}: clés inconnues {sorted(unknown)}")
    request = example.get("request")
    response = example.get("response")
    if not isinstance(request, dict):
        errors.append(f"{ctx}: request manquant")
        return None
    if not isinstance(response, dict):
        errors.append(f"{ctx}: response manquant")
        return None
    req_unknown = set(request) - {"method", "path", "headers", "query", "pathParams", "body"}
    if req_unknown:
        errors.append(f"{ctx}: request: clés inconnues {sorted(req_unknown)}")
    resp_unknown = set(response) - {"status", "headers", "body"}
    if resp_unknown:
        errors.append(f"{ctx}: response: clés inconnues {sorted(resp_unknown)}")

    method = request.get("method")
    path = request.get("path")
    if not isinstance(method, str) or method.upper() != method or not isinstance(path, str):
        errors.append(f"{ctx}: request.method et request.path sont obligatoires")
        return None
    key = (method, path)
    info = ops.get(key)
    if info is None:
        errors.append(f"{ctx}: opération absente du contrat OpenAPI : {method} {path}")
        return None
    op = info["op"]

    headers_in = request.get("headers") or {}
    query_in = request.get("query") or {}
    path_params_in = request.get("pathParams") or {}
    if not isinstance(headers_in, dict) or not isinstance(query_in, dict) or not isinstance(path_params_in, dict):
        errors.append(f"{ctx}: headers, query et pathParams doivent être des objets")
        return key
    headers_lower = {str(name).lower(): (name, value) for name, value in headers_in.items()}

    status = response.get("status")
    if not isinstance(status, int) or isinstance(status, bool):
        errors.append(f"{ctx}: response.status entier obligatoire")
        return key

    # Sécurité : jeton porteur obligatoire, sauf sur les opérations publiques.
    effective_security = op["security"] if "security" in op else doc.get("security", [])
    needs_auth = has_bearer(effective_security)
    auth_entry = headers_lower.get("authorization")
    if needs_auth:
        if auth_entry is None:
            if status != 401:
                errors.append(f"{ctx}: en-tête Authorization obligatoire (sauf réponse 401)")
        else:
            value = str(auth_entry[1])
            if not value.startswith("Bearer ") or len(value) <= len("Bearer "):
                errors.append(f"{ctx}: Authorization doit valoir 'Bearer <jeton>'")
    elif auth_entry is not None:
        errors.append(f"{ctx}: opération publique : en-tête Authorization interdit")

    # Paramètres de chemin.
    params = info["params"]
    declared_path = {
        name: param for (location, name), param in params.items() if location == "path"
    }
    if set(path_params_in) != set(declared_path):
        errors.append(
            f"{ctx}: pathParams {sorted(path_params_in)} != paramètres du chemin "
            f"{sorted(declared_path)}"
        )
    for name, value in path_params_in.items():
        param = declared_path.get(name)
        if param is not None:
            schema = param_schema(doc, param)
            errors.extend(schema_errors(doc, schema, value, f"{ctx}: pathParams.{name}"))

    # Paramètres de requête.
    for name, value in query_in.items():
        param = params.get(("query", name))
        if param is None:
            errors.append(f"{ctx}: query: paramètre inconnu {name!r}")
            continue
        schema = param_schema(doc, param)
        errors.extend(
            schema_errors(doc, schema, coerce_param(value, schema), f"{ctx}: query.{name}")
        )
    for (location, name), param in params.items():
        if location == "query" and param.get("required") is True and name not in query_in:
            errors.append(f"{ctx}: query: paramètre obligatoire manquant {name!r}")

    # En-têtes.
    standard_headers = {"authorization", "content-type", "accept", "x-request-id", "user-agent"}
    declared_headers = {
        name: param for (location, name), param in params.items() if location == "header"
    }
    declared_headers_lower = {name.lower(): (name, param) for name, param in declared_headers.items()}
    body = request.get("body")
    has_body = body is not None
    for raw_name, value in headers_in.items():
        lower = str(raw_name).lower()
        if lower in standard_headers:
            continue
        if lower in declared_headers_lower:
            _, param = declared_headers_lower[lower]
            schema = param_schema(doc, param)
            errors.extend(
                schema_errors(
                    doc, schema, coerce_param(value, schema), f"{ctx}: headers.{raw_name}"
                )
            )
        else:
            errors.append(f"{ctx}: header inconnu {raw_name!r}")
    for lower, (name, param) in declared_headers_lower.items():
        if param.get("required") is True and lower not in headers_lower:
            errors.append(f"{ctx}: header obligatoire manquant {name!r}")
    content_type_req = headers_lower.get("content-type")
    if has_body:
        if content_type_req is None:
            errors.append(f"{ctx}: Content-Type: application/json obligatoire avec un corps")
        elif str(content_type_req[1]).lower() != "application/json":
            errors.append(f"{ctx}: Content-Type doit valoir application/json")
    elif content_type_req is not None:
        errors.append(f"{ctx}: Content-Type interdit sans corps")

    # Corps de requête.
    request_body_raw = op.get("requestBody")
    if request_body_raw is not None:
        try:
            request_body = (
                resolve_pointer(doc, request_body_raw["$ref"])
                if isinstance(request_body_raw, dict) and "$ref" in request_body_raw
                else request_body_raw
            )
        except KeyError:
            request_body = None
        if isinstance(request_body, dict):
            if has_body:
                media = (request_body.get("content") or {}).get("application/json")
                if not isinstance(media, dict) or not isinstance(media.get("schema"), dict):
                    errors.append(f"{ctx}: requestBody application/json absent du contrat")
                else:
                    errors.extend(schema_errors(doc, media["schema"], body, f"{ctx}: body"))
            elif request_body.get("required") is True:
                errors.append(f"{ctx}: requestBody obligatoire manquant")
    elif has_body:
        errors.append(f"{ctx}: corps fourni sur une opération sans requestBody")

    # Réponse.
    responses = info["responses"]
    status_key = str(status)
    if status_key in responses:
        response_raw = responses[status_key]
    elif "default" in responses:
        response_raw = responses["default"]
    else:
        errors.append(f"{ctx}: statut {status} non déclaré pour {method} {path}")
        return key
    try:
        contract_response = (
            resolve_pointer(doc, response_raw["$ref"])
            if isinstance(response_raw, dict) and "$ref" in response_raw
            else response_raw
        )
    except KeyError as exc:
        errors.append(f"{ctx}: réponse {status}: $ref invalide ({exc})")
        return key
    if not isinstance(contract_response, dict):
        errors.append(f"{ctx}: réponse {status}: contrat invalide")
        return key

    response_headers_in = response.get("headers") or {}
    if not isinstance(response_headers_in, dict):
        errors.append(f"{ctx}: response.headers doit être un objet")
        response_headers_in = {}
    response_headers_lower = {
        str(name).lower(): (name, value) for name, value in response_headers_in.items()
    }
    for header_name, header_def in (contract_response.get("headers") or {}).items():
        entry = response_headers_lower.get(header_name.lower())
        if entry is None:
            errors.append(f"{ctx}: réponse {status}: en-tête {header_name} obligatoire dans l'exemple")
            continue
        header_schema = header_def.get("schema") if isinstance(header_def, dict) else None
        if isinstance(header_schema, dict):
            errors.extend(
                schema_errors(
                    doc,
                    header_schema,
                    coerce_param(entry[1], header_schema),
                    f"{ctx}: réponse headers.{entry[0]}",
                )
            )

    content = contract_response.get("content") or {}
    response_body = response.get("body")
    content_type_resp = response_headers_lower.get("content-type")
    if content:
        if content_type_resp is None:
            errors.append(f"{ctx}: réponse {status}: Content-Type obligatoire")
        if "application/json" in content:
            if response_body is None:
                errors.append(f"{ctx}: réponse {status}: corps JSON manquant")
            else:
                schema = content["application/json"].get("schema")
                if isinstance(schema, dict):
                    errors.extend(
                        schema_errors(doc, schema, response_body, f"{ctx}: réponse {status}")
                    )
                else:
                    errors.append(f"{ctx}: réponse {status}: schéma JSON absent")
            if content_type_resp is not None and str(content_type_resp[1]).lower() != "application/json":
                errors.append(f"{ctx}: réponse {status}: Content-Type doit valoir application/json")
        else:
            if response_body is not None:
                errors.append(f"{ctx}: réponse {status}: corps binaire, body doit être null")
            media_types = {media.lower() for media in content}
            if (
                content_type_resp is not None
                and str(content_type_resp[1]).lower() not in media_types
            ):
                errors.append(
                    f"{ctx}: réponse {status}: Content-Type {content_type_resp[1]!r} "
                    f"hors contrat {sorted(media_types)}"
                )
    else:
        if response_body is not None:
            errors.append(f"{ctx}: réponse {status}: aucun corps attendu")
        if content_type_resp is not None:
            errors.append(f"{ctx}: réponse {status}: Content-Type interdit sans corps")

    if status == 400:
        errors.append(f"{ctx}: réponse 400 interdite (utiliser 422)")
    if status >= 400:
        code = None
        if isinstance(response_body, dict):
            error_obj = response_body.get("error")
            if isinstance(error_obj, dict):
                code = error_obj.get("code")
        if not isinstance(code, str):
            errors.append(f"{ctx}: réponse {status}: body.error.code manquant")
        else:
            allowed = ALLOWED_ERROR_CODES_BY_STATUS.get(status)
            if allowed is not None and code not in allowed:
                errors.append(
                    f"{ctx}: réponse {status}: code {code!r} hors contrat {sorted(allowed)}"
                )
    return key


# ────────────────────────────────────────────────────────────────
#  Validation des exemples WebSocket
# ────────────────────────────────────────────────────────────────

TOPIC_RE = re.compile(
    r"^(?:house|status|commands|ui\.layout|scenes|groups|macros|actions|cameras|network|"
    r"presence|modes|device:[^/\s]+|room:[^/\s]+|floorplan:[^/\s]+|camera:[^/\s]+|"
    r"command:[^/\s]+|assistant:[^/\s]+)$"
)

CLOSE_CODES = {
    1000: "Fermeture normale",
    4401: "Jeton ou ticket invalide, expiré, révoqué ou changé de rôle",
    4403: "Rôle insuffisant ou session d'un autre appareil",
    4408: "Battement de cœur dépassé",
    4429: "Trop de sessions ou de messages",
    1011: "Erreur interne du serveur",
}

STATE_CLIENT_SCHEMAS = {
    "hello": obj(
        ["type"],
        {
            "type": {"const": "hello"},
            "since": {"type": "integer", "minimum": 0},
            "topics": arr({"type": "string"}),
            "mode": {"type": "string", "maxLength": 32},
        },
    ),
    "subscribe": obj(
        ["type", "topics"],
        {
            "type": {"const": "subscribe"},
            "topics": arr({"type": "string"}, minItems=1),
            "since": {"type": "integer", "minimum": 0},
        },
    ),
    "unsubscribe": obj(
        ["type", "topics"],
        {
            "type": {"const": "unsubscribe"},
            "topics": arr({"type": "string"}, minItems=1),
        },
    ),
    "ping": obj(
        ["type"],
        {
            "type": {"const": "ping"},
            "id": {"oneOf": [{"type": "string"}, {"type": "integer"}]},
        },
    ),
    "pong": obj(["type"], {"type": {"const": "pong"}}),
}

EVENT_ENVELOPE = obj(
    ["seq", "ts", "topic", "type", "data"],
    {
        "seq": {"type": "integer", "minimum": 0},
        "ts": dt(),
        "topic": {"type": "string"},
        "type": {"type": "string"},
        "data": {"type": "object"},
    },
)

SNAPSHOT_SCHEMA = obj(
    ["type", "seq", "ts", "topics", "data"],
    {
        "type": {"const": "snapshot"},
        "seq": {"type": "integer", "minimum": 0},
        "ts": dt(),
        "topics": arr({"type": "string"}, minItems=1),
        "data": {"type": "object"},
    },
)

SNAPSHOT_TOPIC_SCHEMAS = {
    "house": obj(
        ["devices", "rooms", "scenes"],
        {"devices": arr(ref("Device")), "rooms": arr(ref("Room")), "scenes": arr(ref("Scene"))},
        additional=True,
    ),
    "status": obj(
        ["ready", "subsystems"],
        {"ready": {"type": "boolean"}, "subsystems": arr(ref("SubsystemHealth"))},
    ),
    "ui.layout": ref("Layout"),
}

STATE_EVENTS = {
    "state.changed": {
        "topics": [r"^device:[^/\s]+$"],
        "schema": obj(
            ["quality", "online"],
            {
                "quality": {"type": "string", "enum": ["confirmed", "estimated", "stale"]},
                "online": {"type": "boolean"},
            },
            additional=True,
        ),
    },
    "device.updated": {
        "topics": ["house"],
        "schema": obj(
            ["deviceId", "name", "type", "capabilities"],
            {
                "deviceId": {"type": "string"},
                "name": {"type": "string"},
                "type": {"type": "string"},
                "roomId": {"type": "string"},
                "floor": {"type": "string"},
                "capabilities": arr({"type": "string"}),
                "vendor": {"type": "string"},
                "model": {"type": "string"},
                "source": {"type": "string"},
            },
            additional=True,
        ),
    },
    "device.added": {"topics": ["house"], "schema": ref("Device")},
    "device.removed": {
        "topics": ["house"],
        "schema": obj(["deviceId"], {"deviceId": {"type": "string"}}),
    },
    "room.updated": {"topics": ["house"], "schema": ref("Room")},
    "scene.updated": {"topics": ["scenes"], "schema": ref("Scene")},
    "presence.changed": {
        "topics": ["presence"],
        "schema": obj(
            ["roomId", "present"],
            {"roomId": {"type": "string"}, "present": {"type": "boolean"}},
        ),
    },
    "mode.changed": {
        "topics": ["modes"],
        "schema": obj(
            ["mode", "previous"],
            {"mode": {"type": "string"}, "previous": {"type": "string"}},
        ),
    },
    "command.updated": {
        "topics": ["commands", r"^command:[^/\s]+$"],
        "schema": ref("Command"),
    },
    "actions.updated": {
        "topics": ["actions"],
        "schema": obj(
            ["actionId", "definition"],
            {"actionId": {"type": "string"}, "definition": ref("ActionDefinition")},
        ),
    },
    "groups.updated": {"topics": ["groups"], "schema": ref("Group")},
    "macros.updated": {"topics": ["macros"], "schema": ref("Macro")},
    "floorplan.updated": {
        "topics": [r"^floorplan:[^/\s]+$"],
        "schema": obj(
            ["floor", "version", "changedItemId"],
            {
                "floor": {"type": "string"},
                "version": {"type": "string"},
                "changedItemId": {"type": "string"},
            },
        ),
    },
    "floorplan.item.changed": {
        "topics": [r"^floorplan:[^/\s]+$"],
        "schema": obj(["item"], {"item": ref("FloorplanItem")}),
    },
    "floorplan.item.removed": {
        "topics": [r"^floorplan:[^/\s]+$"],
        "schema": obj(["itemId"], {"itemId": {"type": "string"}}),
    },
    "network.updated": {
        "topics": ["network"],
        "schema": obj(
            ["generatedAt", "nodeCount", "onlineCount"],
            {
                "generatedAt": dt(),
                "nodeCount": {"type": "integer", "minimum": 0},
                "onlineCount": {"type": "integer", "minimum": 0},
            },
        ),
    },
    "camera.state.changed": {
        "topics": ["cameras", r"^camera:[^/\s]+$"],
        "schema": obj(
            ["online", "private", "streamAvailable"],
            {
                "online": {"type": "boolean"},
                "private": {"type": "boolean"},
                "streamAvailable": {"type": "boolean"},
            },
        ),
    },
    "camera.session.ending": {
        "topics": [r"^camera:[^/\s]+$"],
        "schema": obj(
            ["sessionId", "expiresAt"],
            {"sessionId": {"type": "string"}, "expiresAt": dt()},
        ),
    },
    "ui.layout": {
        "topics": ["ui.layout"],
        "schema": obj(["layout"], {"layout": ref("Layout")}),
    },
    "ui.layouts.updated": {
        "topics": ["ui.layout"],
        "schema": obj(
            ["layoutId", "revision", "deleted"],
            {
                "layoutId": {"type": "string"},
                "revision": {"type": "integer", "minimum": 1},
                "deleted": {"type": "boolean"},
            },
        ),
    },
    "assistant.started": {
        "topics": [r"^assistant:[^/\s]+$"],
        "schema": obj(["commandId"], {"commandId": {"type": "string"}}),
    },
    "assistant.final": {"topics": [r"^assistant:[^/\s]+$"], "schema": ref("AssistantAnswer")},
    "assistant.error": {"topics": [r"^assistant:[^/\s]+$"], "schema": ref("ErrorDetail")},
    "status.changed": {
        "topics": ["status"],
        "schema": obj(
            ["ready", "subsystems"],
            {"ready": {"type": "boolean"}, "subsystems": arr(ref("SubsystemHealth"))},
        ),
    },
    "resync.required": {
        "topics": ["tous"],
        "schema": obj(["reason"], {"reason": {"const": "gap_too_old"}}),
    },
}

VOICE_CLIENT_SCHEMAS = {
    "voice.start": obj(["type"], {"type": {"const": "voice.start"}}),
    "voice.stop": obj(["type"], {"type": {"const": "voice.stop"}}),
    "voice.cancel": obj(["type"], {"type": {"const": "voice.cancel"}}),
    "ping": obj(
        ["type"],
        {
            "type": {"const": "ping"},
            "id": {"oneOf": [{"type": "string"}, {"type": "integer"}]},
        },
    ),
}

VOICE_SERVER_ENVELOPE = obj(
    ["ts", "type", "data"],
    {
        "ts": dt(),
        "type": {"type": "string"},
        "data": {"type": "object"},
    },
)

VOICE_SERVER_DATA = {
    "pong": obj(
        [],
        {"id": {"oneOf": [{"type": "string"}, {"type": "integer"}]}},
        additional=True,
    ),
    "voice.started": obj(
        ["voiceSessionId", "ts"],
        {"voiceSessionId": {"type": "string"}, "ts": dt()},
    ),
    "voice.partial": obj(["text"], {"text": {"type": "string"}}),
    "voice.final": obj(["text"], {"text": {"type": "string"}}),
    "voice.reply": obj(
        ["text", "conversationId"],
        {"text": {"type": "string"}, "conversationId": {"type": "string"}},
    ),
    "voice.audio": obj(
        ["audioId", "url", "expiresAt"],
        {
            "audioId": {"type": "string"},
            "url": {"type": "string", "pattern": r"^/api/v1/voice/audio/[^/]+$"},
            "expiresAt": dt(),
        },
    ),
    "voice.ended": obj(
        ["reason"],
        {
            "reason": {
                "type": "string",
                "enum": ["released", "max_duration", "cancelled", "no_speech", "error"],
            }
        },
    ),
    "voice.error": ref("ErrorDetail"),
}

VOICE_ENDED_REASONS = {"released", "max_duration", "cancelled", "no_speech", "error"}

BINARY_FRAME = {
    "encoding": "opus",
    "sampleRate": 48000,
    "channels": 1,
    "frameMs": 20,
    "countPerMessage": 1,
    "maxBytes": 64000,
}


def topic_allowed(event_type, topic):
    for rule in STATE_EVENTS[event_type]["topics"]:
        if rule.startswith("^"):
            if re.fullmatch(rule, topic):
                return True
        elif rule == topic:
            return True
    return False


def validate_state_snapshot(doc, message, ctx, errors):
    errors.extend(schema_errors(doc, SNAPSHOT_SCHEMA, message, ctx))
    topics = message.get("topics")
    data = message.get("data")
    if not isinstance(topics, list) or not isinstance(data, dict):
        return
    for topic in topics:
        if not isinstance(topic, str) or not TOPIC_RE.fullmatch(topic):
            errors.append(f"{ctx}: sujet invalide {topic!r}")
    if set(data) != set(topics):
        errors.append(f"{ctx}: data doit contenir exactement les sujets du snapshot")
    for topic, value in data.items():
        schema = SNAPSHOT_TOPIC_SCHEMAS.get(topic)
        if schema is not None:
            errors.extend(schema_errors(doc, schema, value, f"{ctx}: data.{topic}"))


def validate_ws_example(doc, example, ctx, errors, coverage):
    if not isinstance(example, dict):
        errors.append(f"{ctx}: objet attendu")
        return
    unknown = set(example) - {"id", "description", "channel", "direction", "message", "binary", "close"}
    if unknown:
        errors.append(f"{ctx}: clés inconnues {sorted(unknown)}")
    channel = example.get("channel")
    direction = example.get("direction")
    if channel not in ("state", "voice"):
        errors.append(f"{ctx}: channel doit valoir state ou voice")
        return
    if direction not in ("client->server", "server->client"):
        errors.append(f"{ctx}: direction doit valoir client->server ou server->client")
        return
    kinds = [kind for kind in ("message", "binary", "close") if kind in example]
    if len(kinds) != 1:
        errors.append(f"{ctx}: exactement un champ parmi message, binary, close")
        return
    kind = kinds[0]

    if kind == "close":
        if direction != "server->client":
            errors.append(f"{ctx}: une fermeture va du serveur vers le client")
        close = example.get("close")
        if not isinstance(close, dict):
            errors.append(f"{ctx}: close doit être un objet")
            return
        close_unknown = set(close) - {"code", "reason"}
        if close_unknown:
            errors.append(f"{ctx}: close: clés inconnues {sorted(close_unknown)}")
        code = close.get("code")
        reason = close.get("reason")
        if not isinstance(code, int) or isinstance(code, bool) or code not in CLOSE_CODES:
            errors.append(f"{ctx}: code de fermeture {code!r} hors contrat {sorted(CLOSE_CODES)}")
        else:
            coverage["close_codes"].add(code)
        if not isinstance(reason, str) or not reason.strip():
            errors.append(f"{ctx}: close.reason obligatoire")
        return

    if kind == "binary":
        if channel != "voice" or direction != "client->server":
            errors.append(f"{ctx}: une trame binaire va sur le WebSocket voix, du client vers le serveur")
        binary = example.get("binary")
        if binary != BINARY_FRAME:
            errors.append(f"{ctx}: trame binaire hors contrat : {json.dumps(binary, ensure_ascii=False)}")
        coverage["binary"] += 1
        return

    message = example.get("message")
    if not isinstance(message, dict):
        errors.append(f"{ctx}: message doit être un objet JSON")
        return

    if channel == "state" and direction == "client->server":
        msg_type = message.get("type")
        schema = STATE_CLIENT_SCHEMAS.get(msg_type)
        if schema is None:
            errors.append(f"{ctx}: type de message client inconnu {msg_type!r}")
            return
        errors.extend(schema_errors(doc, schema, message, ctx))
        topics = message.get("topics")
        if isinstance(topics, list):
            for topic in topics:
                if not isinstance(topic, str) or not TOPIC_RE.fullmatch(topic):
                    errors.append(f"{ctx}: sujet invalide {topic!r}")
        coverage["state_client"].add(msg_type)
        return

    if channel == "state" and direction == "server->client":
        msg_type = message.get("type")
        if msg_type == "snapshot":
            validate_state_snapshot(doc, message, ctx, errors)
            coverage["state_server"].add("snapshot")
            return
        if msg_type not in STATE_EVENTS:
            errors.append(f"{ctx}: type d'événement serveur inconnu {msg_type!r}")
            return
        errors.extend(schema_errors(doc, EVENT_ENVELOPE, message, ctx))
        topic = message.get("topic")
        if not isinstance(topic, str) or not topic_allowed(msg_type, topic):
            errors.append(f"{ctx}: sujet {topic!r} invalide pour {msg_type}")
        if msg_type == "floorplan.updated":
            data = message.get("data")
            floor = data.get("floor") if isinstance(data, dict) else None
            if floor is not None and topic != f"floorplan:{floor}":
                errors.append(f"{ctx}: topic {topic!r} doit correspondre à floorplan:{floor}")
        errors.extend(
            schema_errors(doc, STATE_EVENTS[msg_type]["schema"], message.get("data"), f"{ctx}: data")
        )
        coverage["state_server"].add(msg_type)
        return

    if channel == "voice" and direction == "client->server":
        msg_type = message.get("type")
        schema = VOICE_CLIENT_SCHEMAS.get(msg_type)
        if schema is None:
            errors.append(f"{ctx}: type de message texte client inconnu {msg_type!r}")
            return
        errors.extend(schema_errors(doc, schema, message, ctx))
        coverage["voice_client"].add(msg_type)
        return

    # channel == "voice" et direction == "server->client"
    msg_type = message.get("type")
    if msg_type not in VOICE_SERVER_DATA:
        errors.append(f"{ctx}: type d'événement serveur voix inconnu {msg_type!r}")
        return
    errors.extend(schema_errors(doc, VOICE_SERVER_ENVELOPE, message, ctx))
    data = message.get("data")
    errors.extend(schema_errors(doc, VOICE_SERVER_DATA[msg_type], data, f"{ctx}: data"))
    coverage["voice_server"].add(msg_type)
    if msg_type == "voice.ended" and isinstance(data, dict):
        reason = data.get("reason")
        if isinstance(reason, str):
            coverage["voice_reasons"].add(reason)


# ────────────────────────────────────────────────────────────────
#  Fichiers d'exemples et couverture
# ────────────────────────────────────────────────────────────────


def check_wrapper(data, filename, kind, errors):
    if not isinstance(data, dict):
        errors.append(f"{filename}: objet JSON attendu")
        return None
    if data.get("contract") != CONTRACT:
        errors.append(f"{filename}: contract doit valoir {CONTRACT!r}")
    if data.get("version") != CONTRACT_VERSION:
        errors.append(f"{filename}: version doit valoir {CONTRACT_VERSION}")
    if data.get("kind") != kind:
        errors.append(f"{filename}: kind doit valoir {kind!r}")
    unknown = set(data) - {"contract", "version", "kind", "examples"}
    if unknown:
        errors.append(f"{filename}: clés inconnues {sorted(unknown)}")
    examples = data.get("examples")
    if not isinstance(examples, list) or not examples:
        errors.append(f"{filename}: examples manquant ou vide")
        return None
    return examples


def register_example_id(example, index, filename, seen_ids, errors):
    ctx = f"{filename}[{index}]"
    ex_id = example.get("id") if isinstance(example, dict) else None
    if not isinstance(ex_id, str) or not ID_RE.fullmatch(ex_id):
        errors.append(f"{ctx}: id invalide ou absent")
    else:
        ctx = f"{filename}:{ex_id}"
        if ex_id in seen_ids:
            errors.append(f"{ctx}: id en double")
        seen_ids.add(ex_id)
    if not isinstance(example, dict):
        return ctx
    description = example.get("description")
    if not isinstance(description, str) or not description.strip():
        errors.append(f"{ctx}: description obligatoire")
    return ctx


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Valide le contrat OpenAPI et les exemples HTTP/WebSocket de l'API EXO v1."
    )
    parser.add_argument("--openapi", type=Path, default=DEFAULT_OPENAPI)
    parser.add_argument("--examples-dir", type=Path, default=DEFAULT_EXAMPLES)
    args = parser.parse_args(argv)

    errors = []
    try:
        with open(args.openapi, encoding="utf-8") as handle:
            doc = yaml.load(handle, Loader=Yaml12Loader)
    except (OSError, yaml.YAMLError) as exc:
        print(f"ERREUR: lecture OpenAPI impossible : {exc}", file=sys.stderr)
        return 1

    openapi_errors, ops, schema_examples, schema_count = validate_openapi(doc)
    errors.extend(openapi_errors)

    examples_dir = args.examples_dir
    if not examples_dir.is_dir():
        errors.append(f"Exemples: dossier introuvable {examples_dir}")
        files = []
    else:
        files = sorted(examples_dir.glob("*.json"))
    if not files:
        errors.append(f"Exemples: aucun fichier JSON dans {examples_dir}")

    seen_ids = set()
    covered_ops = set()
    coverage = {
        "state_client": set(),
        "state_server": set(),
        "voice_client": set(),
        "voice_server": set(),
        "voice_reasons": set(),
        "close_codes": set(),
        "binary": 0,
    }
    http_files = ws_files = 0
    http_count = ws_count = 0

    for file_path in files:
        try:
            with open(file_path, encoding="utf-8") as handle:
                data = json.load(handle)
        except (OSError, json.JSONDecodeError) as exc:
            errors.append(f"{file_path.name}: JSON invalide : {exc}")
            continue
        kind = data.get("kind") if isinstance(data, dict) else None
        if kind not in ("http", "websocket"):
            errors.append(f"{file_path.name}: kind doit valoir http ou websocket")
            continue
        wrapper_errors = []
        examples = check_wrapper(data, file_path.name, kind, wrapper_errors)
        errors.extend(wrapper_errors)
        if examples is None:
            continue
        if kind == "http":
            http_files += 1
            for index, example in enumerate(examples):
                http_count += 1
                ctx = register_example_id(example, index, file_path.name, seen_ids, errors)
                key = validate_http_example(doc, ops, example, ctx, errors)
                if key is not None:
                    covered_ops.add(key)
        else:
            ws_files += 1
            for index, example in enumerate(examples):
                ws_count += 1
                ctx = register_example_id(example, index, file_path.name, seen_ids, errors)
                validate_ws_example(doc, example, ctx, errors, coverage)

    for method, path in sorted(ops):
        if (method, path) not in covered_ops:
            errors.append(f"Couverture HTTP: aucun exemple pour {method} {path}")
    if "snapshot" not in coverage["state_server"]:
        errors.append("Couverture WebSocket: aucun exemple pour snapshot")
    for msg_type in STATE_CLIENT_SCHEMAS:
        if msg_type not in coverage["state_client"]:
            errors.append(f"Couverture WebSocket: aucun exemple client pour {msg_type}")
    for event_type in STATE_EVENTS:
        if event_type not in coverage["state_server"]:
            errors.append(f"Couverture WebSocket: aucun exemple serveur pour {event_type}")
    for msg_type in VOICE_CLIENT_SCHEMAS:
        if msg_type not in coverage["voice_client"]:
            errors.append(f"Couverture WebSocket voix: aucun exemple client pour {msg_type}")
    for msg_type in VOICE_SERVER_DATA:
        if msg_type not in coverage["voice_server"]:
            errors.append(f"Couverture WebSocket voix: aucun exemple serveur pour {msg_type}")
    for reason in sorted(VOICE_ENDED_REASONS):
        if reason not in coverage["voice_reasons"]:
            errors.append(f"Couverture WebSocket voix: aucun exemple voice.ended pour {reason}")
    if coverage["binary"] == 0:
        errors.append("Couverture WebSocket voix: aucun exemple de trame binaire Opus")
    for code in sorted(CLOSE_CODES):
        if code not in coverage["close_codes"]:
            errors.append(f"Couverture WebSocket: aucun exemple de fermeture {code}")

    if errors:
        for message in errors:
            print(f"ERREUR: {message}", file=sys.stderr)
        print(f"ECHEC: {len(errors)} erreur(s) de contrat.", file=sys.stderr)
        return 1

    print(
        f"OpenAPI valide : {args.openapi} ({len(ops)} opérations, {schema_count} schémas, "
        f"{schema_examples} exemples internes)"
    )
    print(
        f"Exemples HTTP valides : {http_files} fichier(s), {http_count} exemple(s), "
        f"{len(covered_ops)} opérations couvertes"
    )
    print(
        f"Exemples WebSocket valides : {ws_files} fichier(s), {ws_count} exemple(s), "
        f"{len(coverage['state_server']) + len(coverage['voice_server'])} types serveur couverts"
    )
    print("OK : contrat api-v1 valide")
    return 0


if __name__ == "__main__":
    sys.exit(main())
