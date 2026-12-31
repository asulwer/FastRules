#pragma once

// What differs between the databases: how a table is defined, and how a transaction
// sees the same data from its first query to its last.

#include <fastrules/rule_result.hpp>
#include <soci/soci.h>
#include <string>
#include <string_view>
#include <utility>

#ifdef FASTRULES_DB_ODBC
#include <soci/odbc/soci-odbc.h>
#endif

namespace fastrules::ext::detail {

enum class Database { SQLite, PostgreSQL, MySQL, SqlServer };

/// @throws RuleException for a database without support
inline Database databaseOf(soci::session& session) {
    const std::string backend = session.get_backend_name();
    if (backend == "sqlite3") {
        return Database::SQLite;
    }
    if (backend == "postgresql") {
        return Database::PostgreSQL;
    }
    if (backend == "mysql") {
        return Database::MySQL;
    }
#ifdef FASTRULES_DB_ODBC
    if (backend == "odbc") {
        const auto* odbc = static_cast<soci::odbc_session_backend*>(session.get_backend());
        if (odbc->get_database_product() == soci::odbc_session_backend::prod_mssql) {
            return Database::SqlServer;
        }
        throw RuleException("With ODBC, FastRules only supports SQL Server. For SQLite, PostgreSQL and MySQL, "
                            "use the backend of that name");
    }
#endif
    throw RuleException("FastRules does not support the database backend '" + backend + "'");
}

/// Create a table unless it exists. In @p columns, {text}, {key}, {bool}, {true} and
/// {time} stand for what the database calls them. {key} is for text of at most 255
/// characters, which can be part of a primary key.
inline void createTable(soci::session& session, const std::string& name, std::string columns) {
    using Words = std::pair<std::string_view, std::string_view>;
    const auto translate = [&columns](std::initializer_list<Words> words) {
        for (const auto& [placeholder, word] : words) {
            for (auto at = columns.find(placeholder); at != std::string::npos;
                 at = columns.find(placeholder, at + word.size())) {
                columns.replace(at, placeholder.size(), word);
            }
        }
    };

    std::string start = "CREATE TABLE IF NOT EXISTS " + name;
    std::string options;
    switch (databaseOf(session)) {
    case Database::SQLite:
    case Database::PostgreSQL:
        translate({{"{text}", "TEXT"},
                   {"{key}", "VARCHAR(255)"},
                   {"{bool}", "BOOLEAN"},
                   {"{true}", "TRUE"},
                   {"{time}", "TIMESTAMP"}});
        break;
    case Database::MySQL:
        // TEXT ends at 64 KB. TIMESTAMP converts between time zones, and has no value
        // for the hour that daylight saving time skips.
        translate({{"{text}", "LONGTEXT"},
                   {"{key}", "VARCHAR(255)"},
                   {"{bool}", "BOOLEAN"},
                   {"{true}", "TRUE"},
                   {"{time}", "DATETIME"}});
        // By default, "Combat" and "combat" would be the same name.
        options = " ENGINE=InnoDB DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin";
        break;
    case Database::SqlServer:
        translate({{"{text}", "NVARCHAR(MAX) COLLATE Latin1_General_100_BIN2"},
                   {"{key}", "NVARCHAR(255) COLLATE Latin1_General_100_BIN2"},
                   {"{bool}", "SMALLINT"},
                   {"{true}", "1"},
                   {"{time}", "DATETIME2(0)"}});
        start = "IF OBJECT_ID(N'" + name + "', N'U') IS NULL CREATE TABLE " + name;
        break;
    }
    session << start + " (" + columns + ")" + options;
}

/// A transaction for loading something with several queries. All of them see the
/// database as it was at the first one, never half of what another connection saves.
class ReadTransaction {
  public:
    explicit ReadTransaction(soci::session& session) : isolation_(session), transaction_(session) {
        // By default, PostgreSQL shows each query what was saved until then. SQLite and
        // MySQL already do what we need.
        if (isolation_.database == Database::PostgreSQL) {
            session << "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY";
        }
    }
    void finish() {
        transaction_.commit();
    }

  private:
    /// SQL Server keeps the level for the connection, so it is set before the
    /// transaction and set back after it.
    struct Isolation {
        explicit Isolation(soci::session& s) : session(s), database(databaseOf(s)) {
#ifdef FASTRULES_DB_ODBC
            if (database == Database::SqlServer) {
                // Serializable gives the same, but waits for those who save, and they for us.
                int hasSnapshots = 0;
                session << "SELECT COUNT(*) FROM sys.databases WHERE name = DB_NAME() AND snapshot_isolation_state = 1",
                    soci::into(hasSnapshots);
                if (!setLevel(hasSnapshots != 0 ? kSnapshot : SQL_TXN_SERIALIZABLE)) {
                    throw RuleException("Cannot set the isolation level of the connection to SQL Server");
                }
            }
#endif
        }
        ~Isolation() {
#ifdef FASTRULES_DB_ODBC
            if (database == Database::SqlServer) {
                setLevel(SQL_TXN_READ_COMMITTED);
            }
#endif
        }
        Isolation(const Isolation&) = delete;
        Isolation& operator=(const Isolation&) = delete;
        Isolation(Isolation&&) = delete;
        Isolation& operator=(Isolation&&) = delete;

        soci::session& session;
        Database database;

#ifdef FASTRULES_DB_ODBC
      private:
        // From msodbcsql.h, which is not always installed
        static constexpr SQLINTEGER kIsolation = 1227; // SQL_COPT_SS_TXN_ISOLATION
        static constexpr SQLULEN kSnapshot = 0x20;     // SQL_TXN_SS_SNAPSHOT

        /// Not with SET TRANSACTION ISOLATION LEVEL: SOCI prepares every statement, and
        /// SQL Server takes the level back when a prepared statement ends.
        bool setLevel(SQLULEN level) const noexcept {
            const auto* odbc = static_cast<soci::odbc_session_backend*>(session.get_backend());
            // NOLINTNEXTLINE(performance-no-int-to-ptr): that is how ODBC takes a number
            return SQL_SUCCEEDED(
                SQLSetConnectAttr(odbc->hdbc_, kIsolation, reinterpret_cast<SQLPOINTER>(level), SQL_IS_UINTEGER));
        }
#endif
    };

    Isolation isolation_; // before transaction_, so that it ends after it
    soci::transaction transaction_;
};

} // namespace fastrules::ext::detail
