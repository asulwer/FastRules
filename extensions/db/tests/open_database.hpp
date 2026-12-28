#pragma once

#include <fastrules/db_repository.hpp>

#include <cstdlib>
#include <memory>
#include <string>

/// The PostgreSQL server to test with, or empty to test with SQLite.
inline std::string postgresqlServer() {
    const char* server = std::getenv("FASTRULES_TEST_POSTGRESQL"); // NOLINT(concurrency-mt-unsafe)
    return server != nullptr ? server : "";
}

/// A new, empty database for one test: in memory, or a schema in PostgreSQL that is
/// removed when the last user of the session is gone.
class TestDatabase {
  public:
    TestDatabase() {
        using fastrules::ext::DbConnectionFactory;
        if (postgresqlServer().empty()) {
            session_ = DbConnectionFactory::create("sqlite3", ":memory:");
            return;
        }
        static int count = 0;
        schema_ = "fastrules_test_" + std::to_string(++count);
        const auto owner = DbConnectionFactory::create("postgresql", postgresqlServer());
        *owner << "SET client_min_messages TO warning";
        *owner << "DROP SCHEMA IF EXISTS " + schema_ + " CASCADE";
        *owner << "CREATE SCHEMA " + schema_;
        auto session = connect();
        session_ = std::shared_ptr<soci::session>(session.get(), [owner, session, schema = schema_](soci::session*) {
            *owner << "DROP SCHEMA " + schema + " CASCADE";
        });
    }

    [[nodiscard]] const std::shared_ptr<soci::session>& session() const {
        return session_;
    }

    /// Another connection to the same database; PostgreSQL only.
    [[nodiscard]] std::shared_ptr<soci::session> connect() const {
        auto session = fastrules::ext::DbConnectionFactory::create("postgresql", postgresqlServer());
        *session << "SET client_min_messages TO warning";
        *session << "SET search_path TO " + schema_;
        return session;
    }

  private:
    std::string schema_;
    std::shared_ptr<soci::session> session_;
};

inline std::shared_ptr<soci::session> openDatabase() {
    return TestDatabase().session();
}
