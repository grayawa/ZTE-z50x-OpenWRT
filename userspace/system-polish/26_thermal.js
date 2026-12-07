'use strict';
'require baseclass';
'require fs';

function progressbar(value, max) {
	var vn = parseFloat(value) || 0,
	    mn = parseFloat(max) || 105,
	    pc = Math.max(0, Math.min(100, Math.floor((100 / mn) * vn)));

	return E('div', {
		'class': 'cbi-progressbar',
		'title': '%.1f °C / %.1f °C (%d%%)'.format(vn, mn, pc)
	}, E('div', { 'style': 'width:%.2f%%'.format(pc) }));
}

return baseclass.extend({
	title: _('Thermal'),

	load: function() {
		return Promise.all([
			L.resolveDefault(fs.read('/sys/class/thermal/thermal_zone0/temp'), ''),
			L.resolveDefault(fs.read('/sys/class/thermal/thermal_zone0/trip_point_0_temp'), '105000')
		]);
	},

	render: function(data) {
		var cur_mc = parseInt((data[0] || '').trim(), 10);
		var crit_mc = parseInt((data[1] || '105000').trim(), 10) || 105000;
		var cur_c = isNaN(cur_mc) ? null : (cur_mc / 1000.0);
		var crit_c = crit_mc / 1000.0;

		return E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ 'ZX279128S SoC' ]),
				E('td', { 'class': 'td left' }, [
					(cur_c != null) ? progressbar(cur_c, crit_c) : '?'
				])
			])
		]);
	}
});
