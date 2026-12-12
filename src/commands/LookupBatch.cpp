#include "commands/LookupBatch.h"

#include "storage/Store.h"

namespace enderskull {
namespace msg = messages;
namespace {

msg::Text javaErrorText(JavaError error)
{
    switch (error) {
    case JavaError::UnknownPlayer:
        return msg::kJavaPlayerNotFound;
    case JavaError::NoSkin:
        return msg::kJavaNoSkin;
    case JavaError::MissingTexture:
        return msg::kJavaTextureNotFound;
    case JavaError::InvalidTexture:
        return msg::kJavaInvalidTexture;
    case JavaError::Unavailable:
        return msg::kMojangUnavailable;
    }
    return msg::kJavaLookupFailed;
}

msg::Text bedrockErrorText(BedrockError error)
{
    switch (error) {
    case BedrockError::InvalidGamertag:
        return msg::kInvalidGamertag;
    case BedrockError::UnknownGamertag:
        return msg::kUnknownGamertag;
    case BedrockError::NoModel:
        return msg::kNoModel;
    case BedrockError::UnsupportedModel:
        return msg::kUnsupportedModel;
    case BedrockError::ResolverUnavailable:
        return msg::kXboxUnavailable;
    case BedrockError::ModelUnavailable:
        return msg::kModelUnavailable;
    }
    return msg::kBedrockLookupFailed;
}

}  // namespace

LookupOutcome PrepareHead::operator()(const JavaResult &result) const
{
    if (const auto *error = std::get_if<JavaError>(&result)) {
        return javaErrorText(*error);
    }
    const auto &skin = std::get<JavaSkin>(result);
    store.saveSkin(skin.texture);
    return LookupHead{skin.texture.key, skin.player_name.empty()
                                            ? std::string(msg::kJavaTextureHead.get(language))
                                            : msg::kPlayerHead.get(language, skin.player_name)};
}

LookupOutcome PrepareHead::operator()(const BedrockResult &result) const
{
    if (const auto *error = std::get_if<BedrockError>(&result)) {
        return bedrockErrorText(*error);
    }
    if (auto key = store.saveModel(std::get<HeadModel>(result))) {
        // The spelling of a gamertag belongs to the recipient, not the normalized lookup key.
        return LookupHead{std::move(*key), {}};
    }
    return msg::kModelSaveFailed;
}

}  // namespace enderskull
