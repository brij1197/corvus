#include "corvus/db/redis_connection.h"
#include <cstdarg>
#include <cstdlib>
#include <stdexcept>

namespace corvus::db
{

    std::string RedisReply::str() const
    {
        if (!reply_ || reply_->type == REDIS_REPLY_NIL)
            return "";
        if (reply_->type != REDIS_REPLY_STRING &&
            reply_->type != REDIS_REPLY_STATUS)
            throw RedisCommandError("Reply is not a string");
        return std::string(reply_->str, reply_->len);
    }

    long long RedisReply::integer() const
    {
        if (!reply_ || reply_->type != REDIS_REPLY_INTEGER)
            throw RedisCommandError("Reply is not an integer");
        return reply_->integer;
    }

    RedisConnection::RedisConnection(const RedisConfig &config) : config_(config)
    {
        reconnect();
    }

    RedisConnection::~RedisConnection()
    {
        if (ctx_)
        {
            redisFree(ctx_);
            ctx_ = nullptr;
        }
    }

    RedisConnection::RedisConnection(RedisConnection &&other) noexcept
        : ctx_(other.ctx_), config_(std::move(other.config_))
    {
        other.ctx_ = nullptr;
    }

    RedisConnection &RedisConnection::operator=(RedisConnection &&other) noexcept
    {
        if (this != &other)
        {
            if (ctx_)
            {
                redisFree(ctx_);
            }
            ctx_ = other.ctx_;
            config_ = std::move(other.config_);
            other.ctx_ = nullptr;
        }
        return *this;
    }

    bool RedisConnection::is_connected() const noexcept
    {
        return ctx_ != nullptr && ctx_->err == 0;
    }

    void RedisConnection::reconnect()
    {
        if (ctx_)
        {
            redisFree(ctx_);
            ctx_ = nullptr;
        }

        struct timeval tv;
        tv.tv_sec = config_.connect_timeout_ms / 1000;
        tv.tv_usec = (config_.connect_timeout_ms % 1000) * 1000;

        ctx_ = redisConnectWithTimeout(
            config_.host.c_str(), config_.port, tv);

        if (!ctx_)
            throw RedisConfigError(
                "Failed to allocate Redis context for " +
                config_.host + ":" + std::to_string(config_.port));

        if (ctx_->err)
        {
            std::string msg = "Redis connection failed to" +
                              config_.host + ":" +
                              std::to_string(config_.port) + ": " +
                              ctx_->errstr;
            redisFree(ctx_);
            ctx_ = nullptr;
            throw RedisConfigError(msg);
        }

        apply_timeouts();
        authenticate();
        select_db();
    }
    void RedisConnection::apply_timeouts()
    {
        struct timeval tv;
        tv.tv_sec = config_.command_timeout_ms / 1000;
        tv.tv_usec = (config_.command_timeout_ms % 1000) * 1000;

        redisSetTimeout(ctx_, tv);
    }

    void RedisConnection::authenticate()
    {
        if (config_.password.empty())
            return;

        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "AUTH %s", config_.password.c_str()));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisConfigError(
                "Redis AUTH failed: " +
                (reply ? std::string(reply->str) : "null reply"));
    }

    void RedisConnection::select_db()
    {
        if (config_.db == 0)
            return;

        auto *r = static_cast<redisReply *>(redisCommand(ctx_, "SELECT %d", config_.db));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisConfigError(
                "Redis SELECT " + std::to_string(config_.db) + " failed: " +
                (reply ? std::string(reply->str) : "null reply"));
    }

    void RedisConnection::check_connection()
    {
        if (!is_connected())
            throw RedisCommandError("Redis conneciton is not open");
    }

    bool RedisConnection::ping()
    {
        check_connection();
        auto *r = static_cast<redisReply *>(redisCommand(ctx_, "PING"));
        RedisReply reply(r);
        return reply && reply.is_status() &&
               std::string(reply->str) == "PONG";
    }

    void RedisConnection::set(const std::string &key, const std::string &value, int ttl_seconds)
    {
        check_connection();
        redisReply *r;
        if (ttl_seconds > 0)
        {
            r = static_cast<redisReply *>(
                redisCommand(ctx_, "SET %s %b EX %d",
                             key.c_str(),
                             value.data(), value.size(),
                             ttl_seconds));
        }
        else
        {
            r = static_cast<redisReply *>(
                redisCommand(ctx_, "SET %s %b",
                             key.c_str(),
                             value.data(), value.size()));
        }
        RedisReply reply(r);
        if (!reply || reply.is_error())
            throw RedisCommandError(
                "SET failed: " +
                (reply ? std::string(reply->str) : "null reply"));
    }

    std::string RedisConnection::get(const std::string &key)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "GET %s", key.c_str()));
        RedisReply reply(r);

        if (!reply)
            throw RedisCommandError("GET returned null reply");
        if (reply.is_error())
            throw RedisCommandError("GET failed: " + std::string(reply->str));
        if (reply.is_nil())
            return "";

        return reply.str();
    }

    long long RedisConnection::del(const std::string &key)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "DEL %s", key.c_str()));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisCommandError(
                "DEL failed: " +
                (reply ? std::string(reply->str) : "null reply"));
        return reply.integer();
    }

    long long RedisConnection::exists(const std::string &key)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "EXISTS %s", key.c_str()));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisCommandError(
                "EXISTS failed: " +
                (reply ? std::string(reply->str) : "null reply"));
        return reply.integer();
    }

    void RedisConnection::hset(const std::string &key,
                               const std::string &field,
                               const std::string &value)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "HSET %s %s %b",
                         key.c_str(), field.c_str(),
                         value.data(), value.size()));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisCommandError(
                "HSET failed: " +
                (reply ? std::string(reply->str) : "null reply"));
    }

    std::string RedisConnection::hget(const std::string &key, const std::string &field)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "HGET %s %s", key.c_str(), field.c_str()));
        RedisReply reply(r);

        if (!reply)
            throw RedisCommandError("HGET returned null reply");
        if (reply.is_error())
            throw RedisCommandError("HGET failed: " + std::string(reply->str));
        if (reply.is_nil())
            return "";

        return reply.str();
    }

    std::unordered_map<std::string, std::string>
    RedisConnection::hgetall(const std::string &key)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "HGETALL %s", key.c_str()));
        RedisReply reply(r);

        if (!reply)
            throw RedisCommandError("HGETALL returned null reply");
        if (reply.is_error())
            throw RedisCommandError("HGETALL failed: " + std::string(reply->str));
        if (reply.is_nil())
            return {};

        std::unordered_map<std::string, std::string> result;
        for (size_t i = 0; i < reply->elements; i += 2)
        {
            result[reply->element[i]->str] =
                reply->element[i + 1]->str;
        }
        return result;
    }

    namespace
    {
        // Redis doesn't roll back a script that fails halfway, hence the DEL.
        constexpr const char *kReplaceHash = R"lua(
redis.call('DEL', KEYS[1])
redis.call('HSET', KEYS[1], unpack(ARGV, 2))
local expired = redis.pcall('EXPIRE', KEYS[1], ARGV[1])
if type(expired) == 'table' and expired.err then
  redis.call('DEL', KEYS[1])
  return expired
end
return 1
)lua";
    } // namespace

    void RedisConnection::replace_hash(
        const std::string &key,
        const std::unordered_map<std::string, std::string> &fields,
        int ttl_seconds)
    {
        if (fields.empty())
            return;
        check_connection();

        std::vector<std::string> args{"EVAL", kReplaceHash, "1", key, std::to_string(ttl_seconds)};
        for (const auto &[f, v] : fields)
        {
            args.push_back(f);
            args.push_back(v);
        }

        std::vector<const char *> argv;
        std::vector<std::size_t> argvlen;
        for (const auto &arg : args)
        {
            argv.push_back(arg.data());
            argvlen.push_back(arg.size());
        }

        RedisReply reply(static_cast<redisReply *>(
            redisCommandArgv(ctx_, static_cast<int>(argv.size()), argv.data(), argvlen.data())));
        if (!reply || reply.is_error())
            throw RedisCommandError(
                "replacing hash failed: " +
                (reply ? std::string(reply->str) : "null reply"));
    }

    long long RedisConnection::hdel(const std::string &key,
                                    const std::string &field)
    {
        check_connection();
        auto *r = static_cast<redisReply *>(
            redisCommand(ctx_, "HDEL %s %s", key.c_str(), field.c_str()));
        RedisReply reply(r);

        if (!reply || reply.is_error())
            throw RedisCommandError(
                "HDEL failed: " +
                (reply ? std::string(reply->str) : "null reply"));
        return reply.integer();
    }

    RedisReply RedisConnection::execute(const std::vector<std::string> &command)
    {
        check_connection();

        std::vector<const char *> argv;
        std::vector<std::size_t> argvlen;
        for (const auto &arg : command)
        {
            argv.push_back(arg.data());
            argvlen.push_back(arg.size());
        }
        auto *raw = static_cast<redisReply *>(redisCommandArgv(
            ctx_, static_cast<int>(argv.size()), argv.data(), argvlen.data()));
        if (!raw)
            throw RedisCommandError(std::string("no reply from Redis: ") + ctx_->errstr);
        if (raw->type == REDIS_REPLY_ERROR)
        {
            const RedisReply error(raw);
            throw RedisCommandError(std::string(error->str, error->len));
        }
        return RedisReply(raw);
    }

    std::vector<PipelineReply> RedisConnection::pipeline(
        const std::vector<std::vector<std::string>> &commands)
    {
        check_connection();

        for (const auto &command : commands)
        {
            std::vector<const char *> argv;
            std::vector<std::size_t> argvlen;
            for (const auto &arg : command)
            {
                argv.push_back(arg.data());
                argvlen.push_back(arg.size());
            }
            if (redisAppendCommandArgv(ctx_, static_cast<int>(argv.size()),
                                       argv.data(), argvlen.data()) != REDIS_OK)
                throw RedisCommandError("queueing a pipelined command failed");
        }

        std::vector<PipelineReply> replies(commands.size());
        for (auto &out : replies)
        {
            void *raw = nullptr;
            if (!is_connected() || redisGetReply(ctx_, &raw) != REDIS_OK)
            {
                out.text = std::string("connection lost: ") + ctx_->errstr;
                continue;
            }
            const RedisReply reply(static_cast<redisReply *>(raw));
            out.ok = !reply.is_error();
            out.text.assign(reply->str, reply->len);
        }
        return replies;
    }

    RedisConfig redis_config_from_env()
    {
        auto get = [](const char *var, const char *fb) -> std::string
        {
            const char *val = std::getenv(var);
            return (val && *val) ? val : fb;
        };

        RedisConfig cfg;
        cfg.host = get("CORVUS_REDIS_HOST", "localhost");
        cfg.port = std::stoi(get("CORVUS_REDIS_PORT", "6379"));
        cfg.password = get("CORVUS_REDIS_PASSWORD", "");
        cfg.db = std::stoi(get("CORVUS_REDIS_DB", "0"));
        return cfg;
    }

} // namespace corvus::db