#pragma once

// A SQLite database's tables as workbook sheets, read by hand from the
// file format (no SQL engine in the sandbox): the schema's tables, each
// sheet's first rows under its column names. WAL, encrypted and damaged
// files answer their status and the caller shows their facts instead.

#include "Extract.h"

namespace ws::extract {

Status extractSqliteTable(Source& source, tableproto::Workbook& out);

} // namespace ws::extract
