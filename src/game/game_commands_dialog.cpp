// /dialog (DialogCommand) and the reading of a dialog (net.minecraft.server.dialog): from data/<namespace>/dialog or written out.

#include "command_runner.hpp"

#include "falcon/game/dialog.hpp"
#include "falcon/game/snbt.hpp"
#include "falcon/worldgen/data_ids.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace falcon {

namespace {

using Json = nlohmann::json;

Json readJsonFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return Json();
    Json doc = Json::parse(in, nullptr, false);
    return doc.is_discarded() ? Json() : doc;
}

}  // namespace

// The dialog file an id names, or an empty object's worth of nothing.
Json CommandRunner::dialogFile(const std::string& id, const char* folder) const {
    if (id.find("..") != std::string::npos) return Json();
    return readJsonFile(worldgen::dataFile(s.dataRoot_ / "data", folder, id));
}

// The ids a dialog list names: one, a list of them, or a tag.
std::vector<Json> CommandRunner::dialogsNamed(const Json& field, int depth) const {
    std::vector<Json> out;
    if (depth > 8) return out;
    if (field.is_array()) {
        for (const Json& each : field) {
            for (Json& found : dialogsNamed(each, depth + 1)) out.push_back(std::move(found));
        }
    } else if (field.is_string() && !field.get<std::string>().empty() && field.get<std::string>()[0] == '#') {
        const Json tag = dialogFile(field.get<std::string>().substr(1), "tags/dialog");
        if (tag.is_object() && tag.contains("values")) {
            for (const Json& value : tag["values"]) {
                for (Json& found : dialogsNamed(value.is_object() ? value.value("id", Json()) : value, depth + 1)) out.push_back(std::move(found));
            }
        }
    } else if (field.is_string() || field.is_object()) {
        out.push_back(field);
    }
    return out;
}

std::shared_ptr<const Dialog> CommandRunner::readDialog(const Json& doc) {
    if (!doc.is_object()) return nullptr;
    const std::string type = stripNamespace(doc.value("type", std::string()));
    const auto words = [this](const Json& component) { return component.is_null() ? std::string() : plainText(this->component(component.dump())); };
    const auto wordsAt = [&words](const Json& object, const char* key) { return words(object.value(key, Json())); };

    const auto action = [](const Json& from) {
        DialogAction out;
        if (!from.is_object()) return out;
        std::string kind = stripNamespace(from.value("type", std::string()));
        if (kind == "dynamic/run_command") return DialogAction{DialogAction::Kind::RunCommand, from.value("template", std::string()), true};
        if (kind == "run_command") out = {DialogAction::Kind::RunCommand, from.value("command", std::string())};
        else if (kind == "suggest_command") out = {DialogAction::Kind::SuggestCommand, from.value("command", std::string())};
        else if (kind == "copy_to_clipboard") out = {DialogAction::Kind::Copy, from.value("value", std::string())};
        else if (kind == "open_url") out = {DialogAction::Kind::OpenUrl, from.value("url", std::string())};
        else if (kind == "show_dialog" && from.contains("dialog")) {
            const Json& named = from["dialog"];
            out = {DialogAction::Kind::ShowDialog, named.is_string() ? named.get<std::string>() : named.dump()};
        }
        return out;  // (custom and dynamic/custom go to a server's mods: nothing here hears them)
    };
    const auto button = [&](const Json& from, const char* label, int width) {
        DialogButton out;
        const Json object = from.is_object() ? from : Json::object();
        out.label = object.contains("label") ? words(object["label"]) : s.services_.language.get(label);
        out.tooltip = wordsAt(object, "tooltip");
        out.width = std::clamp(object.value("width", width), 1, 1024);
        out.action = action(object.value("action", Json()));
        return out;
    };

    auto dialog = std::make_shared<Dialog>();
    dialog->title = wordsAt(doc, "title");
    dialog->canCloseWithEscape = doc.value("can_close_with_escape", true);
    dialog->pause = doc.value("pause", true);
    const std::string after = doc.value("after_action", std::string("close"));
    dialog->after = after == "none" ? Dialog::After::None : after == "wait_for_response" ? Dialog::After::WaitForResponse : Dialog::After::Close;

    const Json body = doc.value("body", Json::array());
    for (const Json& element : body.is_array() ? body : Json::array({body})) {
        if (!element.is_object()) continue;
        DialogBodyElement out;
        const std::string kind = stripNamespace(element.value("type", std::string()));
        if (kind == "item") {
            const Json item = element.value("item", Json::object());
            out.item = stripNamespace(item.is_string() ? item.get<std::string>() : item.value("id", std::string()));
            out.count = item.is_object() ? item.value("count", 1) : 1;
            const Json description = element.value("description", Json());
            out.text = description.is_object() && description.contains("contents") ? words(description["contents"]) : words(description);
        } else {
            out.text = wordsAt(element, "contents");
            out.width = std::clamp(element.value("width", 200), 1, 1024);
        }
        dialog->body.push_back(std::move(out));
    }

    for (const Json& input : doc.value("inputs", Json::array())) {
        if (!input.is_object()) continue;
        DialogInput out;
        const std::string kind = stripNamespace(input.value("type", std::string()));
        out.key = input.value("key", std::string());
        out.label = wordsAt(input, "label");
        out.labelVisible = input.value("label_visible", true);
        out.width = std::clamp(input.value("width", 200), 1, 1024);
        if (kind == "text") {
            out.kind = DialogInput::Kind::Text;
            out.initial = input.value("initial", std::string());
            out.maxLength = std::max(1, input.value("max_length", 32));
        } else if (kind == "boolean") {
            out.kind = DialogInput::Kind::Boolean;
            out.on = input.value("initial", false);
            out.onTrue = input.value("on_true", std::string("true"));
            out.onFalse = input.value("on_false", std::string("false"));
        } else if (kind == "single_option") {
            out.kind = DialogInput::Kind::Option;
            for (const Json& option : input.value("options", Json::array())) {
                const std::string id = option.is_string() ? option.get<std::string>() : option.value("id", std::string());
                const std::string shown = option.is_object() && option.contains("display") ? words(option["display"]) : id;
                if (option.is_object() && option.value("initial", false)) out.chosen = static_cast<int>(out.options.size());
                out.options.emplace_back(id, shown);
            }
            if (out.options.empty()) continue;
        } else if (kind == "number_range") {
            out.kind = DialogInput::Kind::Number;
            out.start = input.value("start", 0.0f);
            out.end = input.value("end", 1.0f);
            out.step = input.value("step", 0.0f);
            out.value = input.value("initial", (out.start + out.end) / 2.0f);
            const std::string format = input.value("label_format", std::string("options.generic_value"));
            out.format = s.services_.language.get(format);
        } else {
            continue;
        }
        dialog->inputs.push_back(std::move(out));
    }

    const Json exit = doc.value("exit_action", Json());
    dialog->columns = std::max(1, doc.value("columns", 2));
    if (type == "notice") {
        dialog->footer.push_back(button(doc.value("action", Json()), "gui.ok", 150));
        dialog->escape = dialog->footer.back();
    } else if (type == "confirmation") {
        dialog->footer.push_back(button(doc.value("yes", Json()), "gui.yes", 150));
        dialog->footer.push_back(button(doc.value("no", Json()), "gui.no", 150));
        dialog->escape = dialog->footer.back();
    } else if (type == "multi_action" || type == "server_links" || type == "dialog_list") {
        if (type == "multi_action") {
            for (const Json& each : doc.value("actions", Json::array())) dialog->buttons.push_back(button(each, "gui.ok", 150));
        } else if (type == "dialog_list") {
            const int width = doc.value("button_width", 150);
            for (const Json& named : dialogsNamed(doc.value("dialogs", Json()), 0)) {
                const Json listed = named.is_string() ? dialogFile(named.get<std::string>(), "dialog") : named;
                if (!listed.is_object()) continue;
                DialogButton out;
                out.label = wordsAt(listed, listed.contains("external_title") ? "external_title" : "title");
                out.width = std::clamp(width, 1, 1024);
                out.action = {DialogAction::Kind::ShowDialog, named.is_string() ? named.get<std::string>() : named.dump()};
                dialog->buttons.push_back(std::move(out));
            }
        }  // (server_links: a singleplayer world has no links)
        if (exit.is_object()) {
            dialog->footer.push_back(button(exit, "gui.back", 200));
            dialog->escape = dialog->footer.back();
        }
    } else {
        return nullptr;
    }
    return dialog;
}

// What a command or a button names: an id, or the dialog written out (JSON or SNBT).
bool CommandRunner::openDialog(const std::string& text) {
    Json doc;
    if (!text.empty() && text[0] == '{') {
        doc = Json::parse(text, nullptr, false);
        if (doc.is_discarded()) {
            const std::optional<NbtTag> tag = parseSnbt(text);
            doc = tag ? jsonOfNbt(*tag) : Json();
        }
    } else {
        doc = dialogFile("minecraft:" + stripNamespace(text), "dialog");
    }
    std::shared_ptr<const Dialog> dialog;
    try {
        dialog = readDialog(doc);
    } catch (const Json::exception&) {
        return false;  // (a field of the wrong kind)
    }
    if (!dialog) return false;
    s.dialogRequest_ = std::move(dialog);
    ++s.dialogGeneration_;
    return true;
}

void CommandRunner::dialogCommand() {
    if (!picksPlayer(arg("targets"))) return;
    if (has("clear")) {
        s.dialogRequest_.reset();
        ++s.dialogGeneration_;
        return say(tr("commands.dialog.clear.single", {s.services_.playerName}));
    }
    if (!openDialog(arg("dialog"))) return fail(tr("argument.resource.not_found", {arg("dialog"), "minecraft:dialog"}));
    say(tr("commands.dialog.show.single", {s.services_.playerName}));
}

void GameSession::openQuickActions() {
    CommandRunner runner(*this);
    const std::vector<Json> tagged = runner.dialogsNamed("#minecraft:quick_actions", 0);
    if (tagged.size() == 1) (void)runner.openDialog(tagged[0].is_string() ? tagged[0].get<std::string>() : tagged[0].dump());
    if (tagged.size() > 1) (void)runner.openDialog("minecraft:quick_actions");
}

// A button's show_dialog.
void GameSession::showDialog(const std::string& text) {
    CommandRunner runner(*this);
    (void)runner.openDialog(text);
}

}  // namespace falcon
