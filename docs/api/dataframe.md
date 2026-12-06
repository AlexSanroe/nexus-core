# Module `dataframe.nxd`

NEXUS Standard Library: std/dataframe -- Tabular DataFrame Engine (CSV, Filter, GroupBy, Sort, Describe, Tensor Bridge)

## Classes

### `class DataFrame`

Column-aware tabular DataFrame with functional transforms and direct tensor export

| Method | Description |
| :--- | :--- |
| `init(columns, rows)` | - |
| `count()` | - |
| `col(name)` | Return all values in a single column as a list |
| `head(n)` | Return first n rows as a new DataFrame |
| `select(cols)` | Select a subset of columns |
| `filter(pred_fn)` | Filter rows matching predicate(row) -> bool |
| `add_col(name, fn_row)` | Append a computed column via fn_row(row) -> value |
| `sort_by(col_name, desc)` | Sort rows by column value (set desc=true for descending) |
| `group_agg(group_col, val_col)` | Group rows by group_col and aggregate numeric val_col (count, sum, mean, min, max) |
| `describe_col(col_name)` | Summary statistics for a numeric column |
| `to_tensor(cols)` | Export numeric columns directly into a packed AVX2 float64 tensor (nrows * len(cols)) |
| `to_csv()` | Serialize DataFrame back to CSV text |

## Functions

| Signature | Description |
| :--- | :--- |
| `from_rows(columns, rows)` | Construct a DataFrame from column list and row maps |
| `from_csv(csv_text, coerce_nums)` | Parse CSV text into a DataFrame with optional numeric type inference |
| `read_csv(path, coerce_nums)` | Load a CSV file from disk into a DataFrame |
| `write_csv(df, path)` | Write a DataFrame to disk as CSV |

