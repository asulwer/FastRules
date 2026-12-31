#pragma once

#include <fastrules/db_repository.hpp>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

/// The server to test with: the first of these environment variables that is set to a
/// connection string. Without any, the tests use SQLite.
struct TestServer {
    std::string backend;
    std::string connection;

    static TestServer get() {
        // NOLINTBEGIN(concurrency-mt-unsafe)
        if (const char* server = std::getenv("FASTRULES_TEST_POSTGRESQL")) {
            return {"postgresql", server};
        }
        if (const char* server = std::getenv("FASTRULES_TEST_SQLSERVER")) {
            return {"odbc", server};
        }
        // NOLINTEND(concurrency-mt-unsafe)
        return {"sqlite3", ":memory:"};
    }
};

/// A new, empty database for one test. In PostgreSQL it is a schema, removed when the
/// last user of the session is gone. SQL Server takes long to create a database, so
/// they are used again, and emptied first.
class TestDatabase {
  public:
    TestDatabase() {
        if (server_.backend == "sqlite3") {
            session_ = open();
            return;
        }
        static int count = 0;
        name_ = "fastrules_test_" + std::to_string(++count);
        const auto owner = open();
        std::string remove;
        if (server_.backend == "postgresql") {
            *owner << "SET client_min_messages TO warning";
            *owner << "DROP SCHEMA IF EXISTS " + name_ + " CASCADE";
            *owner << "CREATE SCHEMA " + name_;
            remove = "DROP SCHEMA " + name_ + " CASCADE";
        } else {
            useSqlServer(*owner);
            return;
        }
        auto session = connect();
        session_ = std::shared_ptr<soci::session>(session.get(),
                                                  [owner, session, remove](soci::session*) { *owner << remove; });
    }

    [[nodiscard]] const std::shared_ptr<soci::session>& session() const {
        return session_;
    }

    /// Another connection to the same database; not with SQLite.
    [[nodiscard]] std::shared_ptr<soci::session> connect() const {
        auto session = open();
        if (server_.backend == "postgresql") {
            *session << "SET client_min_messages TO warning";
            *session << "SET search_path TO " + name_;
        }
        return session;
    }

  private:
    /// Take a database that no other test database uses, and empty it.
    void useSqlServer(soci::session& owner) {
        static std::vector<std::weak_ptr<soci::session>> users;
        const auto unused = std::find_if(users.begin(), users.end(), [](const auto& user) { return user.expired(); });
        const auto number = unused - users.begin();
        if (unused == users.end()) {
            users.emplace_back();
        }
        const std::string first = "Database=fastrules_test";
        const auto at = server_.connection.find(first);
        if (at == std::string::npos) {
            throw std::runtime_error("The tests empty the database, so it must be named fastrules_test");
        }
        if (number > 0) {
            const std::string name = "fastrules_test_" + std::to_string(number);
            // Beside the first one, or LocalDB would leave the file in the user's folder.
            std::string file;
            owner << "SELECT CAST(physical_name AS VARCHAR(1000)) FROM sys.database_files WHERE file_id = 1",
                soci::into(file);
            file = file.substr(0, file.find_last_of("/\\") + 1) + name + ".mdf";
            owner << "IF DB_ID('" + name + "') IS NULL CREATE DATABASE " + name + " ON (NAME = " + name
                         + ", FILENAME = '" + file + "')";
            server_.connection.insert(at + first.size(), "_" + std::to_string(number));
        }
        session_ = connect();
        for (const char* table : {"workflow_rules", "workflows", "rule_parameters", "rule_children",
                                  "rule_id_dependencies", "rule_versions", "rule_version_rules", "rules"}) {
            *session_ << std::string("DROP TABLE IF EXISTS ") + table;
        }
        users[static_cast<std::size_t>(number)] = session_;
    }

    [[nodiscard]] std::shared_ptr<soci::session> open() const {
        return fastrules::ext::DbConnectionFactory::create(server_.backend, server_.connection);
    }

    TestServer server_ = TestServer::get();
    std::string name_;
    std::shared_ptr<soci::session> session_;
};

inline std::shared_ptr<soci::session> openDatabase() {
    return TestDatabase().session();
}
