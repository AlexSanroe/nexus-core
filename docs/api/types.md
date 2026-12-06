# Module `types.nxd`

NEXUS Standard Library: std/types -- Runtime Type Guards & Declarative Map/JSON Schema Validation

## Classes

### `class Schema`

Validate a map against a declarative field schema (supports required, type, min, max, min_len)

| Method | Description |
| :--- | :--- |
| `init(name)` | - |
| `field(key, expected_type, opts)` | Add a field rule: rule map may contain { required: bool, min: num, max: num, min_len: int } |
| `validate(obj)` | Validate a map object and return { ok: bool, errors: list } |

## Functions

| Signature | Description |
| :--- | :--- |
| `kind_of(v)` | Return normalized canonical type name: 'num', 'str', 'bool', 'nil', 'list', 'map', or runtime tag |
| `is_num(v)` | - |
| `is_str(v)` | - |
| `is_bool(v)` | - |
| `is_nil(v)` | - |
| `is_list(v)` | - |
| `is_map(v)` | - |
| `matches_type(v, expected)` | Check whether value matches expected type name ('num', 'str', 'bool', 'list', 'map', 'nil', 'any') |
| `schema(name)` | Create a new declarative Schema validator |

