import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

const CPU_PATH = '/run/skyfd-fan-vitals/cpu_fan';
const GPU_PATH = '/run/skyfd-fan-vitals/gpu_fan';
const LOGO_PATH = '/home/skyfd/fan/logo.png';
const REFRESH_SECONDS = 1;

function readPercent(path) {
    try {
        const [ok, contents] = GLib.file_get_contents(path);
        if (!ok)
            return null;

        const text = new TextDecoder('utf-8').decode(contents).trim();
        let value = Number.parseFloat(text);
        if (!Number.isFinite(value))
            return null;

        if (value <= 1)
            value *= 100;

        value = Math.round(value);
        if (value < 0)
            value = 0;
        if (value > 100)
            value = 100;

        return value;
    } catch (e) {
        return null;
    }
}

function fmt(value) {
    return value === null ? '--' : `${value}%`;
}

const SkyfdFanIndicator = GObject.registerClass(
class SkyfdFanIndicator extends PanelMenu.Button {
    _init() {
        super._init(0.0, 'Skyfd Fan');

        this._box = new St.BoxLayout({
            style_class: 'panel-status-menu-box',
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._icon = new St.Icon({
            gicon: new Gio.FileIcon({
                file: Gio.File.new_for_path(LOGO_PATH),
            }),
            style_class: 'system-status-icon',
        });
        this._label = new St.Label({
            text: 'CPU -- GPU --',
            y_align: Clutter.ActorAlign.CENTER,
        });

        this._box.add_child(this._icon);
        this._box.add_child(this._label);
        this.add_child(this._box);

        this._titleItem = new PopupMenu.PopupMenuItem('Skyfd Fan', {
            reactive: false,
            can_focus: false,
        });
        this._cpuItem = new PopupMenu.PopupMenuItem('CPU Fan: --', {
            reactive: false,
            can_focus: false,
        });
        this._gpuItem = new PopupMenu.PopupMenuItem('GPU Fan: --', {
            reactive: false,
            can_focus: false,
        });
        this._statusItem = new PopupMenu.PopupMenuItem('Data: --', {
            reactive: false,
            can_focus: false,
        });

        this.menu.addMenuItem(this._titleItem);
        this.menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        this.menu.addMenuItem(this._cpuItem);
        this.menu.addMenuItem(this._gpuItem);
        this.menu.addMenuItem(this._statusItem);

        this._refresh();
        this._timerId = GLib.timeout_add_seconds(
            GLib.PRIORITY_DEFAULT,
            REFRESH_SECONDS,
            () => {
                this._refresh();
                return GLib.SOURCE_CONTINUE;
            }
        );
    }

    _refresh() {
        const cpu = readPercent(CPU_PATH);
        const gpu = readPercent(GPU_PATH);

        this._label.text = `CPU ${fmt(cpu)}  GPU ${fmt(gpu)}`;
        this._cpuItem.label.text = `CPU Fan: ${fmt(cpu)}`;
        this._gpuItem.label.text = `GPU Fan: ${fmt(gpu)}`;

        if (cpu === null && gpu === null)
            this._statusItem.label.text = 'Data: waiting for skyfd-fan-vitalsd';
        else
            this._statusItem.label.text = 'Data: /run/skyfd-fan-vitals';
    }

    destroy() {
        if (this._timerId) {
            GLib.Source.remove(this._timerId);
            this._timerId = 0;
        }
        super.destroy();
    }
});

export default class SkyfdFanExtension extends Extension {
    enable() {
        this._indicator = new SkyfdFanIndicator();
        Main.panel.addToStatusArea(this.uuid, this._indicator, 0, 'right');
    }

    disable() {
        if (this._indicator) {
            this._indicator.destroy();
            this._indicator = null;
        }
    }
}
