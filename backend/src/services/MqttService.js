const mqtt = require("mqtt");
const { randomUUID } = require("node:crypto");
const { isDeepStrictEqual } = require("node:util");
const { Op } = require("sequelize");
const schemas = require("../validators/mqttValidators");
const AppError = require("../utils/AppError");
const { pageOptions, paginated } = require("../utils/pagination");
const { calcularNivelAgua, resumirNivelAgua, JANELA_NIVEL_AGUA } = require("../utils/reservatorio");

class MqttService {
  constructor({ models, database, env, irrigacaoService, perfilIrrigacaoService, logger = console, connect = mqtt.connect }) {
    Object.assign(this, { models, database, env, logger, connect, perfilIrrigacaoService });
    this.irrigacaoService = irrigacaoService || new (require("./IrrigacaoService"))({ models });
    this.connected = false;
    this.pending = new Set();
    this.regasPendentes = new Map();
  }

  get regaRemotaDisponivel() {
    if (!this.env.MQTT_ENABLED || this.env.MQTT_TEST_MODE ||
        !this.env.MQTT_USERNAME || !this.env.MQTT_PASSWORD) return false;
    const url = new URL(this.env.MQTT_URL);
    return url.protocol === "mqtts:" &&
      !["broker.hivemq.com", "broker.mqtt.cool", "test.mosquitto.org"].includes(url.hostname.toLowerCase().replace(/\.$/, ""));
  }

  async regar(plantaId, usuarioId) {
    if (!this.regaRemotaDisponivel || !this.connected || !this.client?.connected) {
      throw new AppError(503, "REMOTE_WATERING_UNAVAILABLE", "Conecte o backend a um broker MQTT privado com TLS e credenciais.");
    }
    const plant = await this.models.Planta.findOne({ where: { id: plantaId, usuarioId, arquivadaEm: null } });
    if (!plant) throw new AppError(404, "PLANT_NOT_FOUND", "Planta não encontrada.");
    const zone = await this.models.ZonaIrrigacao.findOne({ where: { plantaId } });
    if (!zone) throw new AppError(409, "ZONE_REQUIRED", "Vincule uma zona física à planta.");
    const device = await this.owned(zone.dispositivoId, usuarioId);
    if (device.simulado) throw new AppError(409, "PHYSICAL_DEVICE_REQUIRED", "Selecione um dispositivo físico.");
    if (this.regasPendentes.has(device.id)) throw new AppError(409, "WATERING_PENDING", "Já existe um pedido de rega em andamento.");

    const id = randomUUID();
    const command = { id, zonaId: zone.id, expiraEm: Math.floor(Date.now() / 1000) + 8 };
    return new Promise((resolve, reject) => {
      const finish = (error, result) => {
        clearTimeout(timer);
        this.regasPendentes.delete(device.id);
        if (error) reject(error); else resolve(result);
      };
      const unknown = () => new AppError(504, "WATERING_UNCONFIRMED", "Sem confirmação do ESP32. Confira o histórico antes de tentar novamente.");
      const timer = setTimeout(() => finish(unknown()), 15000);
      this.regasPendentes.set(device.id, { id, zonaId: zone.id, finish });
      try {
        this.client.publish(`${this.env.MQTT_PREFIX}/${device.id}/rega/comando`, JSON.stringify(command),
          { qos: 1, retain: false }, error => {
            if (error && this.regasPendentes.get(device.id)?.id === id) finish(unknown());
          });
      } catch {
        finish(unknown());
      }
    });
  }

  start() {
    if (!this.env.MQTT_ENABLED || this.client) return;
    this.client = this.connect(this.env.MQTT_URL, {
      clientId: this.env.MQTT_CLIENT_ID || `horta-api-${randomUUID()}`,
      username: this.env.MQTT_USERNAME || undefined, password: this.env.MQTT_PASSWORD || undefined,
      clean: true, reconnectPeriod: 5000, connectTimeout: 10000, queueQoSZero: false,
      resubscribe: false,
    });
    this.client.on("connect", () => {
      const topics = ["sensores", "status", "eventos", "config/ack"].map(s => `${this.env.MQTT_PREFIX}/+/${s}`);
      if (this.regaRemotaDisponivel) topics.push(`${this.env.MQTT_PREFIX}/+/rega/bloqueada`);
      this.client.subscribe(topics, { qos: 1 }, (error, grants) => {
        this.connected = !error && grants?.length === topics.length && grants.every(g => g.qos < 128);
        this.logger.info(this.connected ? "MQTT: assinaturas ativas." : "MQTT: assinatura recusada.");
      });
    });
    for (const event of ["close", "offline", "reconnect"]) this.client.on(event, () => { this.connected = false; });
    this.client.on("error", () => this.logger.error("MQTT: falha de conexão ou processamento."));
    // MQTT.js chama handleMessage antes de confirmar o pacote QoS 1.
    // Só confirmamos após persistir; erros de banco forçam nova conexão.
    this.client.handleMessage = (packet, callback) => {
      const task = this.ingest(packet.topic, packet.payload, packet).then(() => callback(), error => {
        this.client.stream?.destroy();
        callback(error);
      });
      this.pending.add(task);
      task.finally(() => this.pending.delete(task));
    };
  }

  async stop() {
    this.connected = false;
    if (this.client) await new Promise(resolve => this.client.end(true, {}, resolve));
    await Promise.allSettled([...this.pending]);
    this.client = null;
  }

  async owned(id, usuarioId, transaction) {
    const device = await this.models.Dispositivo.findOne({
      where: { id, usuarioId, arquivadoEm: null }, transaction,
      ...(transaction ? { lock: transaction.LOCK.UPDATE } : {}),
    });
    if (!device) throw new AppError(404, "DEVICE_NOT_FOUND", "Dispositivo não encontrado.");
    return device;
  }

  async zone(deviceId, zonaId, transaction) {
    const zone = await this.models.ZonaIrrigacao.findOne({
      where: { id: zonaId, dispositivoId: deviceId }, transaction,
      ...(transaction ? { lock: transaction.LOCK.UPDATE } : {}),
    });
    if (!zone) throw new AppError(404, "ZONE_NOT_FOUND", "Zona não encontrada.");
    return zone;
  }

  async ingest(topic, payload, packet = {}) {
    const prefix = `${this.env.MQTT_PREFIX}/`;
    if (!topic.startsWith(prefix) || payload.length > 16384) return false;
    const [deviceId, ...parts] = topic.slice(prefix.length).split("/");
    const type = parts.join("/");
    if (type === "rega/bloqueada") {
      const pending = this.regasPendentes.get(deviceId);
      if (!pending || packet.retain || !this.regaRemotaDisponivel) return false;
      let data;
      try { data = JSON.parse(payload.toString("utf8")); } catch { return false; }
      if (data?.id !== pending.id || data.zonaId !== pending.zonaId ||
          typeof data.motivo !== "string" || !data.motivo || data.motivo.length > 200) return false;
      pending.finish(new AppError(409, "WATERING_BLOCKED", data.motivo));
      return true;
    }
    const schema = { sensores: schemas.sensores, status: schemas.status, eventos: schemas.eventos, "config/ack": schemas.ack }[type];
    if (!schema || (packet.retain && type !== "status")) return false;
    let parsed;
    try { parsed = schema.safeParse(JSON.parse(payload.toString("utf8"))); } catch { return false; }
    if (!parsed.success || parsed.data.dispositivoId !== deviceId) return false;
    const data = parsed.data;
    if (this.env.MQTT_TEST_MODE && !data.simulado) {
      const monitoramento = ["sensores", "status", "config/ack"].includes(type) ||
        (type === "eventos" && ["FALHA_SENSOR", "RESERVATORIO_BAIXO"].includes(data.tipo));
      const regaBancada = this.env.MQTT_HARDWARE_IRRIGATION && type === "eventos" &&
        ["IRRIGACAO_INICIADA", "IRRIGACAO_FINALIZADA"].includes(data.tipo) && data.irrigacaoId && !data.configuracaoId;
      if (!this.env.MQTT_HARDWARE_MONITORING || (!monitoramento && !regaBancada)) return false;
    }
    const saved = await this.database.transaction(async transaction => {
      const device = await this.models.Dispositivo.findOne({ where: { id: deviceId, arquivadoEm: null }, transaction, lock: transaction.LOCK.UPDATE });
      if (!device || device.simulado !== data.simulado) return false;
      const existing = await this.models.MensagemMqtt.findOne({ where: { dispositivoId: deviceId, mensagemId: data.mensagemId }, transaction });
      if (existing) return false;
      const zone = data.zonaId ? await this.models.ZonaIrrigacao.findOne({ where: { id: data.zonaId, dispositivoId: deviceId }, transaction, lock: transaction.LOCK.UPDATE }) : null;
      if (data.zonaId && !zone) return false;
      let config;
      if (type === "config/ack") {
        config = await this.models.ConfiguracaoMqtt.findOne({ where: { id: data.configuracaoId, dispositivoId: deviceId, zonaId: data.zonaId }, transaction, lock: transaction.LOCK.UPDATE });
        if (!config) return false;
      }
      if (type === "eventos" && !await this.irrigacaoService.record(data, zone, transaction)) return false;
      const values = { ...data };
      if (type === "sensores") {
        if (!data.simulado && Object.hasOwn(data, "umidadeSoloBruta")) values.escalaUmidade = "RELATIVA_CALIBRADA";
        if (data.configuracaoId) {
          const readingConfig = await this.models.ConfiguracaoMqtt.findOne({
            where: { id: data.configuracaoId, dispositivoId: deviceId, zonaId: zone.id, status: "CONFIRMADA" },
            transaction,
          });
          const profile = readingConfig?.dados.irrigacao;
          if (!profile || profile.plantaId !== zone.plantaId) return false;
          if (profile.escalaUmidade) values.escalaUmidade = profile.escalaUmidade;
        }
        if (Object.hasOwn(data, "nivelAguaBruto")) {
          // O bloqueio do dispositivo serializa mensagens concorrentes. Não mistura
          // zonas nem inclui medições posteriores em mensagens que chegaram atrasadas.
          const anteriores = await this.models.MensagemMqtt.findAll({
            where: { dispositivoId: deviceId, zonaId: zone.id, tipo: "sensores",
              medidoEm: { [Op.lte]: new Date(data.medidoEm) } },
            attributes: ["dados"], limit: JANELA_NIVEL_AGUA - 1,
            order: [["medidoEm", "DESC"], ["recebidoEm", "DESC"], ["id", "DESC"]], transaction,
          });
          Object.assign(values, resumirNivelAgua([
            ...anteriores.reverse().map(item => item.dados.nivelAguaBruto), data.nivelAguaBruto,
          ]));
        } else {
          values.nivelAguaPercentual = calcularNivelAgua(zone.calibracao, data);
          values.nivelAguaValido = values.nivelAguaPercentual !== null;
        }
      }
      await this.models.MensagemMqtt.create({ dispositivoId: deviceId, mensagemId: data.mensagemId, zonaId: zone?.id || null, plantaId: zone?.plantaId || null, tipo: type, dados: values, medidoEm: data.medidoEm, recebidoEm: new Date() }, { transaction });
      const changes = {};
      if (!device.ultimaMensagemEm || new Date(data.medidoEm) > new Date(device.ultimaMensagemEm)) changes.ultimaMensagemEm = data.medidoEm;
      if (type === "status" && (!packet.retain || !device.ultimoStatus || Date.parse(data.medidoEm) > Date.parse(device.ultimoStatus.medidoEm))) changes.ultimoStatus = { ...data, recebidoEm: new Date().toISOString() };
      await device.update(changes, { transaction });
      if (config && config.status !== "CONFIRMADA") await config.update({ status: data.aplicada ? "CONFIRMADA" : "ERRO", confirmadaEm: data.aplicada ? new Date() : null }, { transaction });
      return true;
    });
    const pending = this.regasPendentes.get(deviceId);
    if (saved && pending && !data.simulado && type === "eventos" &&
        data.tipo === "IRRIGACAO_FINALIZADA" && pending.id === data.irrigacaoId && pending.zonaId === data.zonaId) {
      pending.finish(data.resultado === "FALHA"
        ? new AppError(409, "WATERING_INTERRUPTED", data.motivoFalha || "O ESP32 interrompeu a rega.")
        : null, { irrigacaoId: data.irrigacaoId, duracaoSegundos: data.duracaoSegundos });
    }
    return saved;
  }

  async listDevices(usuarioId, query) {
    const result = await this.models.Dispositivo.findAndCountAll({ where: { usuarioId, arquivadoEm: null }, ...pageOptions(query), order: [["createdAt", "DESC"], ["id", "DESC"]] });
    return { ...paginated(result, query), mqtt: { habilitado: this.env.MQTT_ENABLED, conectado: this.connected } };
  }

  async saveZone(id, usuarioId, input, zonaId) {
    // Serializa vínculos por usuário para evitar atribuição simultânea da planta.
    return this.database.transaction(async transaction => {
      const owner = await this.models.Usuario.findByPk(usuarioId, { transaction, lock: transaction.LOCK.UPDATE });
      if (!owner) throw new AppError(404, "USER_NOT_FOUND", "Usuário não encontrado.");
      await this.owned(id, usuarioId, transaction);
      const zone = zonaId ? await this.zone(id, zonaId, transaction) : null;
      if (input.plantaId) {
        const plant = await this.models.Planta.findOne({ where: { id: input.plantaId, usuarioId, arquivadaEm: null }, transaction, lock: transaction.LOCK.UPDATE });
        if (!plant) throw new AppError(404, "PLANT_NOT_FOUND", "Planta não encontrada.");
        const assigned = await this.models.ZonaIrrigacao.findOne({ where: { plantaId: input.plantaId }, transaction });
        if (assigned && assigned.id !== zonaId) throw new AppError(409, "PLANT_HAS_ZONE", "Planta já vinculada a uma zona.");
      }
      if (zone) return zone.update(input, { transaction });
      return this.models.ZonaIrrigacao.create({ ...input, dispositivoId: id }, { transaction });
    });
  }

  async bindPlantZone(plantaId, usuarioId, { dispositivoId, zonaId }) {
    return this.database.transaction(async transaction => {
      const lock = transaction.LOCK.UPDATE;
      // Mesmo bloqueio de saveZone: serializa mudanças de vínculo do usuário.
      await this.models.Usuario.findByPk(usuarioId, { transaction, lock });
      await this.owned(dispositivoId, usuarioId, transaction);
      const zone = await this.zone(dispositivoId, zonaId, transaction);
      const plant = await this.models.Planta.findOne({
        where: { id: plantaId, usuarioId, arquivadaEm: null }, transaction, lock,
      });
      if (!plant) throw new AppError(404, "PLANT_NOT_FOUND", "Planta não encontrada.");
      if (zone.plantaId === plant.id) return zone;
      if (zone.plantaId) throw new AppError(409, "ZONE_OCCUPIED", "Zona já vinculada a outra planta.");
      const assigned = await this.models.ZonaIrrigacao.findOne({
        where: { plantaId: plant.id }, transaction,
      });
      if (assigned) throw new AppError(409, "PLANT_HAS_ZONE", "Planta já vinculada a uma zona.");
      return zone.update({ plantaId: plant.id }, { transaction });
    });
  }

  async unbindPlantZone(plantaId, usuarioId) {
    await this.database.transaction(async transaction => {
      const lock = transaction.LOCK.UPDATE;
      // Serializa com as outras rotas de vínculo, inclusive a edição da zona.
      await this.models.Usuario.findByPk(usuarioId, { transaction, lock });
      const plant = await this.models.Planta.findOne({
        where: { id: plantaId, usuarioId }, transaction,
      });
      if (!plant) throw new AppError(404, "PLANT_NOT_FOUND", "Planta não encontrada.");
      const zone = await this.models.ZonaIrrigacao.findOne({
        where: { plantaId }, transaction, lock,
      });
      if (!zone) return;
      // Permite liberar vínculos antigos, mesmo se o dispositivo foi arquivado.
      const device = await this.models.Dispositivo.findOne({
        where: { id: zone.dispositivoId, usuarioId }, transaction,
      });
      if (!device) throw new AppError(404, "DEVICE_NOT_FOUND", "Dispositivo não encontrado.");
      await zone.update({ plantaId: null }, { transaction });
    });
  }

  async history(id, usuarioId, query, type) {
    await this.owned(id, usuarioId);
    return paginated(await this.models.MensagemMqtt.findAndCountAll({ where: { dispositivoId: id, tipo: type }, ...pageOptions(query), order: [["medidoEm", "DESC"], ["id", "DESC"]] }), query);
  }

  async synchronize(id, zonaId, usuarioId, input) {
    const config = await this.database.transaction(async transaction => {
      const device = await this.owned(id, usuarioId, transaction);
      const zone = await this.zone(id, zonaId, transaction);
      if (!isDeepStrictEqual(input.calibracaoReservatorio ?? null, zone.calibracao ?? null)) {
        throw new AppError(409, "CALIBRATION_MISMATCH", "Use a calibração cadastrada na zona.");
      }
      if (input.modo === "SIMULACAO_IRRIGACAO" && !device.simulado) {
        throw new AppError(409, "SIMULATION_DEVICE_REQUIRED", "Use um dispositivo cadastrado como simulado.");
      }
      if (!this.connected) throw new AppError(503, "MQTT_UNAVAILABLE", "Broker MQTT desconectado.");
      const dados = { ...input };
      if (input.modo === "SIMULACAO_IRRIGACAO") {
        const { snapshot, motivo } = await this.irrigationSnapshot(zone, usuarioId, transaction);
        if (snapshot) dados.irrigacao = snapshot;
        else Object.assign(dados, { modo: "MONITORAMENTO", motivoMonitoramento: motivo });
      }
      return this.models.ConfiguracaoMqtt.create({
        dispositivoId: id, zonaId, dados, status: "ENVIADA",
      }, { transaction });
    });
    const { motivoMonitoramento, ...dados } = config.dados;
    const message = { versao: 1, configuracaoId: config.id, dispositivoId: id, zonaId, ...dados };
    try {
      await new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error("Timeout")), 10000);
        this.client.publish(`${this.env.MQTT_PREFIX}/${id}/config`, JSON.stringify(message), { qos: 1, retain: false }, error => { clearTimeout(timer); error ? reject(error) : resolve(); });
      });
    } catch {
      await this.models.ConfiguracaoMqtt.update({ status: "ERRO" }, { where: { id: config.id, status: { [Op.ne]: "CONFIRMADA" } } });
      throw new AppError(503, "MQTT_PUBLISH_FAILED", "Publicação não confirmada pelo broker. Consulte a configuração antes de repetir.");
    }
    return config.reload();
  }

  async irrigationSnapshot(zone, usuarioId, transaction) {
    const lock = transaction.LOCK.UPDATE;
    const plant = zone.plantaId && await this.models.Planta.findOne({
      where: { id: zone.plantaId, usuarioId, arquivadaEm: null }, transaction, lock,
    });
    if (!plant) return { motivo: "SEM_PLANTA_ATIVA" };
    const { perfilAplicado: profile, necessitaRevisao, origem } =
      await this.perfilIrrigacaoService.resolveForPlant(plant, usuarioId, transaction);
    if (!profile) {
      return { motivo: necessitaRevisao ? "PERFIL_REQUER_REVISAO" : "SEM_PERFIL_VINCULADO" };
    }
    const parsed = schemas.irrigationSnapshot.safeParse({
      plantaId: plant.id, perfilIrrigacaoId: profile.id, perfilVersao: profile.versao,
      especieId: plant.especieId, fase: plant.faseAtual,
      perfilNome: profile.nome, origem,
      ...(profile.grupoIrrigacao ? { grupoIrrigacao: profile.grupoIrrigacao } : {}),
      ...(profile.escalaUmidade ? { escalaUmidade: profile.escalaUmidade } : {}),
      umidadeMinima: profile.umidadeMinima, umidadeAlvo: profile.umidadeAlvo,
      duracaoMaximaSegundos: profile.duracaoMaximaSegundos,
      intervaloMinimoSegundos: profile.intervaloMinimoSegundos,
    });
    return parsed.success ? { snapshot: parsed.data } : { motivo: "PERFIL_REQUER_REVISAO" };
  }
}
module.exports = MqttService;
